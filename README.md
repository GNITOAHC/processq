# Processq

[![Production Release](https://github.com/GNITOAHC/processq/actions/workflows/release.yml/badge.svg)](https://github.com/GNITOAHC/processq/actions/workflows/release.yml)

Sometimes we want to run a service or a task in the background, but writing a systemd configuration or using Docker is overkill when all we need is a simple, long-running daemon. This is where `queue` steps in. It runs processes in the background and provides straightforward commands to manage them.

## Installation

### Quick Install

```bash
curl -LsSf https://raw.githubusercontent.com/GNITOAHC/processq/main/install.sh | sh
```

or using `wget`:

```bash
wget -qO- https://raw.githubusercontent.com/GNITOAHC/processq/main/install.sh | sh
```

### Homebrew

```bash
brew tap gnitoahc/tap
brew install gnitoahc/tap/queue
```

### Pre-built binaries

Pre-built binaries are also available on the [releases page](https://github.com/GNITOAHC/processq/releases).

> [!IMPORTANT]
> **Breaking change in this release: state moved to SQLite.**
> Task IDs are now stable numbers that never change or get reused, instead of positions in the
> list. The old PID files in `~/.local/state/processq/` are ignored (not imported, not deleted).
> Before upgrading, stop every task with the **old** binary and make sure the processes are gone,
> then resubmit the tasks with the new one. Do not run old and new binaries side by side.

## Usage

```
Usage: queue [options] <command>

Commands:
  submit, sub, s          Submit a task
  list, ls, l             List tasks (active and lost by default)
  stop, t, x              Stop a task and wait for confirmation
  restart, r              Restart a task, keeping its ID
  delete, rm              Delete a finished or lost task record
  logs                    Show a task's output log

Options:
  -v, --version           Show version information
  -h, --help              Show this help message and exit
```

```sh
queue submit --restart "python train.py"   # prints the new task ID, e.g. 1
queue submit "make && ./run > out.txt"     # one argument: a shell command line
queue submit python3 -c "print('hi')"      # several arguments: each passed through unchanged
queue list                                 # active (and lost) tasks
queue list --all                           # include stopped / exited / failed tasks
queue list --id 1                          # details, including exact log paths
queue restart 1                            # same ID; no second monitor is created
queue stop 1                               # waits until the task has really stopped
queue logs 1 -n 50 -f                      # last 50 stdout lines, then follow (--err for stderr)
queue delete 1                             # remove a finished task's record (logs are kept)
```

`stop`, `restart` and `delete` ask for confirmation; pass `-y`/`--yes` in scripts.

### How it works

Each submitted task gets its own small monitor process, which starts the command with
`bash -c` in a new process group and supervises it. Task state lives in an SQLite database:

- `submit` returns once the monitor has started the command (or reports why it could not).
- `stop` and `restart` write a request into the database. The task's monitor picks it up within
  about half a second, carries it out on the process it owns, and confirms. The CLI never sends
  signals to stored PIDs.
- `stop` sends SIGTERM to the task's process group and SIGKILL after 5 seconds.
- With `--restart`, a command that exits is restarted after 5 seconds. `stop` cancels a pending
  automatic restart.
- `restart` on a running task restarts it inside its existing monitor. On a stopped, exited or
  failed task it starts a new monitor for the same ID, using the caller's current environment.
  `--out DIR` moves the logs; `--restart` / `--no-restart` change the policy (otherwise the stored
  policy is kept).

If `stop`/`restart` gets no confirmation within 15 seconds it says the outcome is **unknown**; the
request stays queued and is applied if the monitor resumes.

### Task status

| Status | Meaning |
| --- | --- |
| `starting` | recorded, monitor starting |
| `running` | command running |
| `restarting` | being restarted, or waiting out the automatic-restart delay |
| `stopping` | stop in progress |
| `stopped` | stopped on request |
| `exited` / `failed` | the command exited with code 0 / non-zero, by signal, or could not start |
| `lost` | the monitor disappeared (e.g. killed), so processq can no longer control the task |

A `lost` task's command may still be running. processq will not signal it, because the stored
PID may now belong to an unrelated process. Check with `queue list --id <id>` (it reports whether
the recorded child still appears to be running), clean it up yourself, then `queue delete <id>`.
Processes that deliberately leave the task's process group are not stopped by `queue stop`.

### Logs and state

- Logs: `<out dir>/queue-<id>-<timestamp>.out` and `.err` (the current directory unless `--out`
  is given). The `.err` file also receives `[queue]` lifecycle messages.
- State: `${XDG_STATE_HOME:-~/.local/state}/processq/state.db` (only an absolute `XDG_STATE_HOME`
  is honored), owner-only permissions. Keep it on a local filesystem. Do not delete or copy the
  `state.db-wal`/`state.db-shm` files while tasks are running; for a backup use
  `sqlite3 state.db ".backup copy.db"`. Deleting the database orphans running tasks and restarts
  IDs at 1.

## Build from source

```sh
git clone --recursive https://github.com/GNITOAHC/processq.git   # or: git submodule update --init --recursive
cd processq
./compile.sh            # produces bin/main; SQLite is compiled in, no system package needed
./tests/run.sh          # storage, lifecycle and fault-injection tests (isolated state dir)
```

Cross-compile by setting `CC` (for example `CC=aarch64-linux-gnu-gcc ./compile.sh`).
`tests/bench.sh` prints latency and idle-CPU measurements.

## License

MIT License - Chao-Ting, Chen
