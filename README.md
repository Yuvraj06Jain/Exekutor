# Distributed Compute Cluster

A small cluster made of three programs:

- **scheduler**: keeps the job queue, picks a worker for each job, tracks worker health
- **worker**: registers its cores/RAM/GPUs, runs the jobs it is given inside a sandbox
- **client**: logs in as a user and submits, watches, cancels and migrates jobs

Everything is plain C with pthreads, Linux only.

## Building

```
make            # builds ./scheduler ./worker ./client
make clean      # removes build/ and the three binaries
```

## Running

Start the programs in this order, each in its own terminal.

### 1. Scheduler

```
./scheduler <port> <FIFO|PRIORITY> [-discovery-port <port>]
```

```
./scheduler 8080 FIFO
./scheduler 8080 PRIORITY -discovery-port 9999
```

- `FIFO` runs jobs in arrival order, `PRIORITY` by `-prio` with aging.
- The scheduler also answers UDP discovery on port 9999 (default), so workers and clients can find it without an address.

### 2. Worker

```
./worker [<scheduler_ip> <scheduler_port>] -cores <n> -ram <MB> [-gpu <n>] [-discovery-port <port>]
```

```
./worker -cores 4 -ram 2048
./worker 127.0.0.1 8080 -cores 8 -ram 4096 -gpu 1
```

- Without an address the worker finds the scheduler by UDP discovery; the address is only a fallback.
- `-cores` and `-ram` are required and are clamped to what the machine really has.
- Run as **root** (`sudo ./worker ...`) so jobs are dropped to user `nobody`. Without root jobs still run, but as the same user as the worker (a warning is printed).
- Draining: type `drain` + Enter or press Ctrl+C once. The worker takes no new jobs and exits when its running jobs finish. Ctrl+C a second time kills the jobs and quits at once.
- Optional environment:
  - `OSN_CACHE_DIR` folder for cached programs (default `./cache`)
  - `OSN_CACHE_SIZE_MB` cache size limit (default 512)

### 3. Client

```
./client [<scheduler_ip> <scheduler_port>] [-user <name>] [-discovery-port <port>]
```

```
./client -user alice
./client 127.0.0.1 8080
```

If `-user` is missing or invalid the client asks for a username (1-31 letters, digits, `_`, `-`, `.`).

Commands at the `client>` prompt:

| Command | What it does |
|---|---|
| `nodes` | list every worker, its state and free resources |
| `submit <binary> -cores <n> -ram <MB> -time <sec> -prio <1-3> [-gpu <n>]` | submit a job |
| `   [-depends-on 1,2,g3] [-group <n>] [-preemptible] [-every <sec>]` | extra submit flags (deps, group, preemption, cron) |
| `status <job_id>` | state, worker, reason, telemetry and checkpoint of a job |
| `logs <job_id> [-f]` | job output; `-f` follows it live, Ctrl+C stops |
| `cancel <job_id>` | cancel a queued, waiting or running job |
| `migrate <job_id>` | move a running job to another worker, resuming from its checkpoint |
| `crons` | list recurring (`-every`) templates |
| `cancel-cron <id>` | stop a recurring template |
| `help` / `quit` | show help / leave |

`<binary>` is either:
- a path containing `/` (e.g. `./hello`): the client turns it into an absolute path, the scheduler reads that file, sends it to the worker and the worker caches it. The file must be executable and readable by the scheduler at that same path.
- a bare command name (e.g. `date`): the worker runs it from its own `PATH`.

No arguments are passed to the program.

### Checkpoints (for job writers)

Each job runs in `/tmp/osn_job_<id>` and gets `OSN_CHECKPOINT_DIR` in its environment. A job that writes its progress to `$OSN_CHECKPOINT_DIR/state` (max 64 KB) is restarted from that file after a rescue, preemption or migration. A job that never writes one starts again from the beginning.

### Quick local demo

```
./scheduler 8080 PRIORITY
sudo ./worker -cores 4 -ram 2048
./client -user alice
client> nodes
client> submit date -cores 1 -ram 64 -time 30 -prio 2
client> status 1
client> logs 1
```

## Assumptions

- Commands are only submitted when a newline (enter) is received so if a pasted block does not end with a newline its last line stay visible at the `client>` prompt until the user presses enter

**Arguments and login**
- The algorithm name is case-sensitive (`FIFO` / `PRIORITY` only); giving `-discovery-port` twice is an error. (`scheduler/config.c`)
- An invalid login closes the connection. Two clients may log in with the same username and both get that user's events. (`scheduler/client_conn.c`)
- If discovery can't start, the scheduler keeps running; workers and clients must then pass the address. (`scheduler/main.c`)

**Ids and permissions**
- Worker ids start at 1001 and job ids at 1, as in the spec's examples. (`scheduler/state.c`)
- Any logged-in user may query (`status`) any job. (`scheduler/client_conn.c`)
- Any logged-in user may read any job's output. (`scheduler/logs.c`)
- Any logged-in user may cancel any job. (`scheduler/cancel.c`)
- Any logged-in user may migrate any job. (`scheduler/migrate.c`)
- Any logged-in user may cancel any cron template. (`scheduler/cron.c`)
- Events for a user with no connected client are dropped, not stored. (`scheduler/events.h`)

**Submitting**
- A bare name found in `PATH` runs by name on the worker; any other binary path is read relative to the scheduler's working directory. (`scheduler/client_conn.c`)

**Scheduling**
- A job counts as RUNNING (and its resources are reserved) from the moment it is assigned. (`scheduler/pass.c`)
- Aging (+1 priority per 10 s, never better than 1) is counted from when the job last entered the queue. (`scheduler/pass.c`)
- When two workers tie on every rule, the one that registered first wins. (`scheduler/pass.c`)

**Workers and network**
- A closed worker connection only makes the worker SUSPECTED; the heartbeat timer is what declares it DEAD. (`scheduler/worker_conn.c`)
- A send that can't finish in 2 s fails, so a frozen peer can't hold up the scheduler. (`scheduler/server.c`)


### Fixed limits

| Value | Setting | Where |
|---|---|---|
| Heartbeat interval | 2 s | `common/types.h` |
| ALIVE -> SUSPECTED | 1 missed heartbeat | `common/types.h` |
| SUSPECTED -> DEAD | 3 missed in a row | `common/types.h` |
| Attempts before FAILED_PERMANENT | 3 | `common/types.h` |
| Job queue size | 1024 | `common/types.h` |
| Output kept per job by scheduler | last 64 KB | `common/types.h` |
| User quota | 50% of all cores | `common/types.h` |
| Checkpoint file size | 64 KB max | `common/types.h` |
| Migration SIGTERM -> SIGKILL | 2 s | `common/types.h` |
| Discovery | 3 tries, 2 s each | `common/types.h` |
| Jobs per worker | 64 | `worker/job.h` |
| Job output file size | 64 MB | `worker/sandbox.c` |
| Processes for jobs run as `nobody` | 64 | `worker/sandbox.c` |

## Files

### `src/common/` (shared by all three programs)

| File | Holds |
|---|---|
| `types.h/.c` | Job/worker structs, states, all shared constants |
| `protocol.h` | Message types and wire structs between programs |
| `net.h/.c` | TCP helpers, framed send/recv of messages |
| `discovery.h/.c` | UDP discovery: scheduler responder, worker/client finder |
| `log.h/.c` | Thread-safe timestamped log lines |
| `hash.h/.c` | SHA-1 of a program file for caching |
| `fileutil.h/.c` | Read whole file, atomic write, path basename |
| `checkpoint.h/.c` | Checkpoint watch, store, restore, describe for status |
| `cache.h` | Scheduler-side caching interface (in `scheduler/cache.c`) |
| `deps.h` | Dependencies and groups interface (in `scheduler/deps.c`) |
| `cron.h` | Recurring jobs interface (in `scheduler/cron.c`) |
| `preempt.h` | Preemption interface (in `scheduler/preempt.c`) |
| `migrate.h` | Migration interface (in `scheduler/migrate.c`) |

### `src/scheduler/`

| File | Holds |
|---|---|
| `main.c` | Startup: parse args, start threads, discovery, server |
| `config.h/.c` | Scheduler command-line parsing and validation |
| `server.h/.c` | Accept loop, one thread per connection |
| `state.h/.c` | Job and worker tables, ids, cluster lock |
| `queue.h/.c` | Bounded job queue (1024) |
| `sched.h/.c` | Scheduler thread that runs passes when triggered |
| `pass.h/.c` | One pass: FIFO/priority order, aging, worker choice |
| `worker_conn.c` | Worker messages: register, heartbeat, updates, output |
| `health.h/.c` | Heartbeat timer: SUSPECTED/DEAD, rescue and retries |
| `client_conn.c` | Client messages: login, submit, status, nodes |
| `clients.h/.c` | Registry of logged-in clients, replies |
| `events.h/.c` | `[Event]` messages pushed to a user's clients |
| `jobinfo.h/.c` | Formats status and nodes text |
| `logs.h/.c` | Per-job output buffer, `logs` and `logs -f` |
| `cancel.h/.c` | Cancel request handling for every job state |
| `jobend.h/.c` | Work done when a job reaches a final state |
| `requeue.h/.c` | Requeue a migrated job without using an attempt |
| `preempt.c` | Preempt lower-priority preemptible jobs for priority 1 |
| `quota.h/.c` | Fair-share quota: users over 50% of cores wait |
| `deps.c` | `-depends-on` and `-group` handling, failure cascade |
| `cron.c` | `-every` templates, injecting copies, `crons` |
| `cache.c` | Tracks worker caches, sends binary only on miss |
| `migrate.c` | `migrate` command: stop job, resume elsewhere |

### `src/worker/`

| File | Holds |
|---|---|
| `main.c` | Startup, connect/register, reconnect loop |
| `config.h/.c` | Worker command-line parsing and validation |
| `capacity.h/.c` | Clamp cores/RAM to the real machine |
| `connect.h/.c` | Discovery/fallback connect and registration |
| `loop.h/.c` | Main event loop, drain and Ctrl+C handling |
| `heartbeat.h/.c` | Sends periodic heartbeats with CPU load |
| `job.h/.c` | Start, watch, kill and reap jobs; timeouts |
| `sandbox.h/.c` | Job dir, drop to `nobody`, resource limits |
| `diagnose.h/.c` | Turns exit status into a readable failure reason |
| `telemetry.h/.c` | RSS, peak RSS, page faults, CPU time, load |
| `output.h/.c` | Streams new job output to the scheduler |
| `binary_cache.h/.c` | On-disk program cache with LRU eviction |

### `src/client/`

| File | Holds |
|---|---|
| `client_main.c` | Arg parsing, login, main prompt loop |
| `client.h` | Client struct and shared function declarations |
| `connection.c` | Connect via discovery/fallback, reconnect |
| `login.c` | Username prompt, validation, login message |
| `commands.c` | Parses prompt commands, help text |
| `submit.c` | `submit` flag parsing and request |
| `events.c` | Prints replies and `[Event]` messages |
| `logs.c` | `logs` / `logs -f` display, Ctrl+C stop |
