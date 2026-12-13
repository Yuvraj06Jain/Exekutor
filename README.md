# Exekutor

A distributed compute cluster written in C on raw TCP and UDP sockets. Users submit programs, a central scheduler picks a machine for each one, and that machine runs it under resource limits and streams the output back. If a machine dies, its jobs are moved to another.

Built by a team of three for the Operating Systems and Networks course at IIIT Hyderabad. Linux, C, pthreads, no external libraries.

## Features

- **Scheduling:** FIFO or priority with aging, preemption, per-user fair-share quotas
- **Fault tolerance:** heartbeats, failure detection, automatic job retry
- **Execution:** privilege dropping, CPU, memory, process and output limits, crash diagnosis
- **Workflows:** job dependencies, job groups, recurring (cron-style) jobs
- **Operations:** live log streaming, live resource usage, cancellation, graceful worker draining
- **Data movement:** content-hashed executable caching, checkpoint-based job migration

## Architecture

Exekutor uses a **centralised coordinator (master-worker) architecture** made of three programs.

| Program | Role |
|---|---|
| **Scheduler** | Owns the job queue and cluster state, decides what runs where |
| **Worker** | One per compute machine; runs jobs and reports results, output and usage |
| **Client** | Command line for submitting, watching, cancelling and migrating jobs |

Workers and clients talk only to the scheduler, never to each other.

### Communication

- **UDP for discovery.** Workers and clients broadcast on the local network to find the scheduler, so no IP address has to be configured. A command-line address serves as fallback.
- **TCP for everything else,** using a custom binary protocol: an 8-byte header (type and length) followed by the payload, with 30 message types covering registration, heartbeats, job control, program transfer, checkpoints, logs and events.

### Scheduler concurrency

The scheduler is multithreaded:

- **One thread per connection** handles each worker and client.
- **One scheduling thread** makes all placement decisions. A condition variable wakes it when something changes, and it also runs at least once per second.
- **One discovery thread** answers UDP broadcasts.

A single cluster lock guards the job and worker tables. It is held only for in-memory work, never during network I/O, so a slow peer cannot stall status queries. Each worker socket has its own send lock.

The worker and client are single-threaded and use `poll()` to watch several inputs at once.

### How a job is placed

1. Queued jobs are ordered by submission time (FIFO) or by priority, where waiting raises a job's priority.
2. A user holding more than half the cluster's cores is passed over if another user is waiting.
3. Only workers with enough free cores, RAM and GPUs qualify.
4. Among them the scheduler prefers an idle worker, then one that already has the program cached, then the lowest CPU load, then the fewest running jobs.
5. If nothing qualifies, a top-priority job may preempt jobs marked preemptible.

### Failure handling

Workers send a heartbeat every 2 seconds. A worker that misses one is marked `SUSPECTED` and gets no new jobs. After three it is marked `DEAD` and its jobs are requeued, up to 3 attempts in total.

Jobs that save their progress to a checkpoint file resume from it on the new worker, and the same mechanism powers `migrate`.

### Job isolation

Each job is a separate process in its own directory. When the worker runs as root, the job is switched to the `nobody` user. The worker enforces limits on CPU time, wall-clock time, memory, process count and output size.

## Build and run

```bash
git clone https://github.com/Yuvraj06Jain/Exekutor.git
cd Exekutor
make
```

Start each program in its own terminal:

```bash
./scheduler 8080 PRIORITY
sudo ./worker -cores 4 -ram 2048
./client -user alice
```

```
client> nodes
client> submit date -cores 1 -ram 64 -time 30 -prio 2
client> logs 1
```

## Client commands

| Command | Purpose |
|---|---|
| `submit <program> -cores <n> -ram <MB> -time <sec> -prio <1-3>` | Submit a job. Optional: `-gpu`, `-depends-on`, `-group`, `-preemptible`, `-every` |
| `nodes` | List workers and free resources |
| `status <id>` | Job state, worker, resource usage, checkpoint |
| `logs <id> [-f]` | Show or follow job output |
| `cancel <id>` / `migrate <id>` | Stop a job, or move it to another worker |
| `crons` / `cancel-cron <id>` | Manage recurring jobs |

## Known limitations

- The scheduler is a single point of failure, and its state is held in memory only.
- There is no authentication or encryption, so run it only on a trusted network.
- Isolation is not a full sandbox: there are no containers, namespaces or system-call filters.
- Programs are run without command-line arguments.
- Messages use host byte order, which assumes all machines share it.

## Code layout

```
src/
├── common/      protocol, networking, discovery, logging, hashing, checkpoints
├── scheduler/   queue, placement, health, dependencies, cron, quotas, preemption
├── worker/      job execution, sandbox, telemetry, program cache
└── client/      prompt, commands, events, log following
```