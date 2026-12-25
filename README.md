# GSD

![The GSD matrix: four quadrants of tasks under a capture bar](share/screenshot.png)

GSD is an Eisenhower matrix for your tasks on Linux. Every task is urgent or not, and important or not, and that places it in one of four quadrants: Do First, Schedule, Delegate, Eliminate. The window answers one question: what do I work on next?

This is the Linux desktop client for [GSD Task Manager](https://gsdtaskmanager.com/), alongside the web, iOS, Mac and Android apps. It is built the way Omarchy's own apps are: Qt Quick and C++, one window, driven from the keyboard, following the desktop's theme and language.

Your tasks stay on this machine, in `~/.local/share/gsd/gsd.sqlite`. There is no account and nothing is sent anywhere.

## Capture

Press `N` and type. Shorthand in the line files the task as you add it:

| You type | It means |
|---|---|
| `!!` | Urgent and important |
| `!` | Urgent |
| `*` | Important |
| `#tag` | A tag |
| a link | Moves to the task's note |

`Ship the deck !! #work` becomes "Ship the deck" in Do First, tagged work. The chip beside the bar shows where the task will land as you type.

## Shortcuts

| Key | Action |
|---|---|
| `N` | Capture a new task |
| Arrows, or `H` `J` `K` `L` | Move between tasks and quadrants |
| `Space` | Complete the task, or bring it back |
| `Enter` or `E` | Edit the task |
| `1` `2` `3` `4` | Move the task to a quadrant |
| `Delete` or `D` | Delete the task |
| `Z` | Snooze the task's reminders |
| `S` | Start or stop the task's timer |
| `A` | Archive the completed task |
| `Shift+A` | Show the archive |
| `T` | Show the trash |
| `V` | Smart views: open, pin, make and change them |
| `R` | In the archive or the trash, restore the task |
| `Ctrl+Z` | Undo |
| `Ctrl+Shift+Z` | Redo |
| `C` | Show or hide completed tasks |
| `Ctrl+K` or `/` | Search tasks and commands |
| `Ctrl+O` | Import a backup |
| `Ctrl+E` | Export a backup |
| `Ctrl+,` | Settings |
| `Esc` or `M` | Back to the matrix from a view, the archive or the trash; `Esc` also leaves the capture bar |
| `Ctrl+S` or `Ctrl+Enter` | Save in the editor |
| `?` | Show or hide the shortcuts |
| `Q` | Quit |

## The archive and the trash

Two places hold what is out of the matrix, and the foot of the window counts both.

- **The archive** is for finished work. `A` puts the selected completed task there, and "Archive the completed tasks" in the command palette puts all of them there at once. `Ctrl+Z` takes either back.
- **The trash** is where a deleted task goes. It stays 30 days, and its row counts them down; on the last one it says so.

The archive can also fill by itself. "Archive completed tasks by themselves" in the settings (`Ctrl+,`) sends a task there once it has been completed for 30, 60 or 90 days. GSD looks when it starts and when a new day begins, and says how many went; `Ctrl+Z` takes that back too. A task you restore from the archive stays in the matrix until the next look. It is off to begin with, and the days can be picked before turning it on.

In either, `Up` and `Down` move along the list, `R` restores the task as it was, and `Delete` removes it for good after asking. "Empty the trash" does that for everything in it. What is deleted for good cannot be undone.

## Smart views

A smart view is one list of the tasks that answer a question, whichever quadrant they are in. `V` lists the views with how many tasks each shows, and `Enter` opens one. Nine are always there, the same nine as in the other GSD apps: Today's Focus, This Week, Overdue Backlog, No Deadline, Recently Added, This Week's Wins, All Completed, Recurring Tasks and Ready to Work, which is every task that waits for nothing.

In a view the task keys are those of the matrix: `Space` completes, `Enter` edits, `Delete` deletes, `1` to `4` move, `S` times. A task that no longer answers the view leaves its list. Tasks with a due date come first, soonest first; a list of completed tasks has the latest first.

In the list of views, `P` pins the view the keyboard is on, so it comes first; five can be pinned. `N` makes a view of your own: a name, and what a task must be to show in it (to do or completed, its quadrants, when it is due, how it repeats, its tags, a piece of text). Everything chosen must hold. `E` changes one of your own and `D` deletes it. The command palette finds a view by its name.

## The editor

`Enter` on a task opens it: title, note, quadrant and tags on one side; due date, repeat and subtasks on the other. `Ctrl+S` saves, and `Esc` asks before it throws changes away.

- **Due date.** Type it as `2026-12-31`, step it a day with `Up` and `Down`, or pick Today, This week (its Friday) or Next week (its Monday). Add a time as `14:30`, or leave it empty for all day. The task's row then says Overdue, Due today, Due tomorrow or Due in so many days.
- **Reminder.** Once there is a date: none, at the due time, or 5, 15 or 30 minutes, 1 or 2 hours, or a day before. A new task starts at 15 minutes, or at the default you set.
- **Repeats.** Daily, weekly or monthly. Completing a task that repeats adds the next one, due a day, a week or a month on, with its subtasks to do again. The finished one stays as history, and one `Ctrl+Z` takes back both.
- **Subtasks.** Type one and press `Enter`. On a subtask, `Space` ticks it, `Alt+Up` and `Alt+Down` move it, and `Delete` removes it. The task's row shows how many are done.
- **Blocked by.** The tasks this one waits for. Type some of a task's title, choose with `Up` and `Down`, and `Enter` adds it; on a blocker, `Delete` removes it. A task that already waits for this one, straight or through others, is shown and cannot be picked, since that would close a circle. A task can wait for 50 others at most.
- **Estimate.** How many minutes it should take, up to a week (10,080). Beside it the editor says what has been tracked, in red once that is over the estimate.

A row says "Blocked by 2" while two of the tasks it waits for are still to do, and "Blocking 1" when another task waits for it. Completing a blocker frees what waited for it. Deleting a task takes it out of every task's blockers, and `Ctrl+Z` puts it back in them.

## Time tracking

`S` starts a timer on the selected task, and `S` again stops it. While it runs, the task's row counts up; afterwards it says what the task has come to, like "Tracked 1h 5m". Each run is rounded down to whole minutes, and the runs are added.

The timer is a note of when it was started, not something that runs: it goes on with GSD closed, and the clock on the row ticks only while a timer runs and the window shows. A task has one timer, and several tasks can be timed at once. Completing a task stops its timer, and a completed task is not timed. `Ctrl+Z` takes back a start or a stop.

## Reminders

A task with a due date reminds you through the desktop's notifications, with buttons to complete it or snooze it an hour; pressing the reminder brings the task up. A task due at a time reminds that long before it. A task due on a day, with no time, reminds at 9:00 that morning, or 9:00 a day earlier for each whole day of warning. The rules are the ones the other GSD apps follow, checked against the same cases.

`Z` snoozes the selected task: 15 or 30 minutes, 1 or 3 hours, until tomorrow or next week. Its row says until when, and `Z` again can end the snooze. "Turn reminders off" in the command palette silences all of them.

`Ctrl+,` opens the settings, and each choice there takes effect as you make it:

- **Default reminder.** How long before it is due a new task reminds: 15 or 30 minutes, 1 or 2 hours, or a day. A task that already has a reminder keeps it.
- **Quiet hours.** Two times on the 24-hour clock, 22:00 to 07:00 to begin with. A reminder that falls between them waits until they end. They may run past midnight.
- Reminders on or off, and whether they come with GSD closed.

Reminders come with GSD closed too. Nothing runs in the background for that: GSD arms a systemd user timer for the time of the next reminder, and the timer runs `gsd remind`, which shows it, arms the one after, and ends once the reminder has left the screen. Because such timers do not outlive a logout, GSD also writes one small unit, `~/.config/systemd/user/gsd-reminders.service`, and enables it, so that each login arms the next reminder again. "Remind only while GSD is open" in the command palette removes the unit and the timer, and so does turning reminders off. This is for the tasks in the usual place; a run with `--data` reminds only while its window is open.

A reminder that comes due while the machine sleeps is shown when it wakes. One that comes due while it is off, or while you are logged out, is not shown late; the task's row says Overdue or Due today instead.

## Backups

`Ctrl+E` writes everything to one JSON file, in the format the web, iOS and Android apps share, so a backup made here imports there and theirs import here. `Ctrl+O` reads one, or name it when starting: `gsd backup.json`.

An import shows what the file holds and asks before it changes anything:

- **Merge** adds the file's tasks beside yours. A task whose id is already taken gets a new one.
- **Replace** makes this app match the file, and says first how many of your tasks that removes. A file with nothing GSD can restore is refused, so another app's export can never empty your matrix.

A row that cannot be read is left out and counted; it never costs the rest of the file. Archived and deleted tasks in a backup are kept and written back out. A backup also carries the settings, for reminders and for archiving by itself: an export writes them, a Replace takes the file's, and a Merge keeps yours. Your own smart views go along too: an export writes them, a Merge adds the file's to yours, and a Replace has the file's instead. Which views are pinned follows the settings: only a Replace takes the file's.

## Sync

Signing in under Settings (`Ctrl+,`) keeps your tasks in step with the GSD apps on your other devices, through the same server and by the same rules as they use. There is no switch for it: signed in, it syncs; signed out, everything stays on this machine and works as before.

Sign in with Google, Apple or GitHub, the way you do in the other apps. GSD opens your browser for it, and the browser comes back to GSD by opening a `gsd://` address, which the installed `gsd.desktop` answers. The sign-in is kept in the desktop's keyring, through `secret-tool`, and on a desktop with no keyring in a file only you can read, beside the tasks. The keyring is not asked for anything until you have signed in once.

- **What syncs.** The tasks in the matrix. The archive, the trash, your smart views and the settings stay on each device, as in the other apps; a backup carries those.
- **When.** After signing in, shortly after each change, when you come back to the window, when the network returns or the machine wakes, every two minutes while the window is in front, and on "Sync now" in Settings or the command palette. Nothing syncs while GSD is closed: a change made just before quitting goes out the next time it is opened.
- **At once.** While the window is in front, and for five minutes after you leave it, GSD also listens to the server, so a task added or changed on another device shows up here as it happens. Should the listening fail, the syncs above carry on without it.
- **Two devices, one task.** The later change wins, by the time it was made. This device keeps what is its own: whether it has reminded you, a snooze, and the notes on tracked time.
- **Deleting and archiving.** A task deleted or archived here is removed from the server, unless another device has changed it since, in which case it comes back. A task deleted on another device is removed here. Completed tasks are archived by themselves only after a sync that finished, so one taken up again elsewhere is not put away.
- **Signed out.** Changes wait and are sent after the next sign-in, except deletes: a task deleted while signed out comes back from the server.
- **Another account.** Signing in to a different account than the tasks here were synced with asks first: keep them, which sends them to the new account too, start fresh, which erases them from this device, or cancel.
- **When it cannot.** The foot of the window says so in a word, and Settings in a sentence: offline, a sign-in that has ended, or changes that could not be sent. Nothing is lost by any of them: the changes wait.

Sync is for the tasks in the usual place. A run with `--data` never signs in and never syncs.

## Status

Working: the matrix, capture with the shared shorthand, the editor (title, note, quadrant, tags, due date and time, repeat, subtasks, blockers, estimate), complete, move, delete, undo and redo, the archive, by hand or by itself, and the trash, reminders, their settings and snooze, time tracking, smart views, the command palette, import and export, and sync with the other GSD apps.

Not here yet: the history of past syncs, and deleting the account, which the other apps do. A smart view from another app that asks for a range of due dates keeps the range, though this app's own editor has no field for it.

## Staying in step with the other apps

The task record and the capture shorthand are a contract shared with the web, iOS and Android clients. `tests/fixtures/cross-platform/` holds byte-identical copies of the fixtures from [gsd-task-manager](https://github.com/vscarpenter/gsd-task-manager): the 40-case capture corpus, the due-time corpus (all 118 cases: 66 for dates and times, 52 for when a reminder fires), and three backup files, which are read, merged, replaced and written back out. The tests run every case, so this client cannot drift from the others unnoticed. When a fixture changes there, copy it here.

## Building

Needs CMake, a C++17 compiler and Qt 6 (base, declarative, SVG, Wayland). On Omarchy they are already installed.

```bash
bin/build                                  # into build/
bin/test                                   # builds, then runs the tests offscreen
cmake --install build --prefix ~/.local    # adds GSD to the app launcher
```

`gsd --data <file>` keeps the tasks in another file, which is how to try things without touching your own.

## License

[MIT](LICENSE)
