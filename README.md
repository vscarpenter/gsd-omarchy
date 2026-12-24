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
| `Ctrl+Z` | Undo |
| `Ctrl+Shift+Z` | Redo |
| `C` | Show or hide completed tasks |
| `Esc` | Leave the capture bar |
| `Ctrl+Enter` | Save in the editor |
| `?` | Show or hide the shortcuts |
| `Q` | Quit |

A deleted task goes to the trash, where it is kept for 30 days.

## Status

A local-only first version. Working: the matrix, capture with the shared shorthand, the editor (title, note, quadrant, tags), complete, move, delete, and undo and redo.

Not here yet: the command palette, import and export in the shared backup format, due dates, recurrence, subtasks, a view of the trash, and sync with the other GSD apps.

## Staying in step with the other apps

The task record and the capture shorthand are a contract shared with the web, iOS and Android clients. `tests/fixtures/cross-platform/` holds byte-identical copies of the fixtures from [gsd-task-manager](https://github.com/vscarpenter/gsd-task-manager): the 40-case capture corpus and three backup files. The tests run every case, so this client cannot drift from the others unnoticed. When a fixture changes there, copy it here.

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
