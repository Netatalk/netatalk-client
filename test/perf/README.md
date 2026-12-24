# Mount benchmarks

`test/perf/` measures a filesystem client end to end: a server, a mount of
one of its volumes, and a benchmark issuing POSIX file operations on the
mount. The two tools know nothing about the protocol behind the mount, so the
same binaries measure the Netatalk FUSE client, a CIFS mount of a Samba share,
an NFS mount or a local directory. The performance dashboard runs them in one
privileged container on loopback, first against the Netatalk (AFP) FUSE mount
and then against the Samba (SMB) CIFS mount of the same directory.
`afp_pipeline`, for the pipeline suite below, mounts nothing: it sends its
lookups through libafpclient.

## Pieces

- `vfs_lantest.c`: the `afp_lantest` test set as POSIX calls. Same test
  names, order, geometry, statistics and CSV columns, the times to the
  microsecond, so the chart and history scripts read its output.
- `vfs_speedtest.c`: the `afp_speedtest` Read, Write, Copy and ServerCopy
  sweeps as POSIX calls, same runs, warmup, statistics and CSV layout.
- `vfs_common.[ch]`: checked file operations, zeroed buffers, the timer
  and fatal-error cleanup, shared by both; `afp_pipeline` takes its option
  parsing, its timer and its exit codes.
- `test_vfs_lantest.t`, `test_vfs_speedtest.t`: the `meson test` checks of
  the CSV layouts and of the cleanup, on a temporary directory.
- `base.Dockerfile`: the Netatalk Debian testsuite image (server, entrypoint)
  plus the newest SQLite release, Samba, the CIFS mount helper, libfuse and
  the flamegraph tools, built once per pinned netatalk commit and content of
  this file.
- `Dockerfile`: that base plus this tree's client and tools, and the
  packages that make and delay the pipeline suite's link, built per PR.
- `entrypoint.sh`: starts the server, delays the loopback link when asked,
  mounts over AFP and, when asked, over SMB, runs one tool per mount into
  `/results`, profiles `afpfsd` when asked.
- `afp_pipeline.c`: lookups through libafpclient with a window of requests
  in flight, for the pipeline suite.
- `run_perftest.sh`: builds the images and runs the pipeline suite over
  delayed links.
- `.github/workflows/perf.yml`: the dashboard. One build job, four
  benchmark jobs (latency charts, the throughput charts on loopback as it
  is and at a 2 ms round trip, flamegraph), one job that merges the metrics
  into `perf-history/history.yml` on `gh-pages` and posts the comment. The
  comment shows the AFP mount with its ratio to the SMB run of the same
  container, AFP/SMB for throughput and SMB/AFP for runtime, so above 1.00
  the Netatalk client was the faster mount, and a chart of that ratio per
  lantest test across PRs; the SMB figures fold away under their own
  heading. `NETATALK_REF` in that file names the netatalk commit that
  supplies the server and the entrypoint.
- `contrib/scripts/plot_lantest.pl`, `plot_speedtest.pl`: the per-run
  charts from the CSVs, the latter with `--ratio-below` the AFP/SMB
  throughput ratio per file size under the throughput chart in one image;
  `plot_perf_history.pl`: the per-test trend across PRs from the history,
  and with `--ratio-prefix` the ratio of two mounts' series. The ratio
  charts draw a parity line at 1.00.
- `.github/scripts/perf_history.pl`: merges a run's metrics into the
  history and writes the comment's tables and stats, with `--ratio` the
  ratio columns and figures; `.github/actions/publish-gh-pages`: publishes
  a chart as `<dir>/pr-<N>.<ext>` on `gh-pages`. The dashboard needs
  nothing from the netatalk repository beyond the server image.

The tools, `afp_pipeline` with them, are built by meson on Linux with
`-Dwith-testsuite=true`, the flag the Netatalk server uses for its own test
suite, and installed beside the other netatalk-client programs, with the
manual pages `vfs_lantest(1)`, `vfs_speedtest(1)` and `afp_pipeline(1)`.

## Data I/O

The tools open their files as a program does, so a transfer takes the path
a copy or an editor takes: the kernel's page
cache and read-ahead, and whatever the client behind the mount holds or
asks ahead. Two rules keep the kernel's cache from answering for the
filesystem. A timed write ends with the file's `close`, which sends what
the kernel or the client still holds. A timed read starts after
`posix_fadvise(POSIX_FADV_DONTNEED)` has dropped the file's cached pages.

The dashboard raises the AFP mount's read-ahead to 1 MiB as root, from
`AFP_READ_AHEAD_KB` in `.github/workflows/perf.yml`. A read then reaches
the client in requests of 1 MiB. Linux before 7.3, which the runners run,
reads a FUSE file in 128 KiB by default, and only root may raise that. The
kernel CIFS client sets its mount's read-ahead to twice its 4 MiB `rsize`.

`copy_file_range()` stands in for the server-side copies: an SMB3 server
runs it as a server-side copy, an NFS 4.2 server as a COPY, a FUSE daemon
through its `copy_file_range` operation when it has one; without an offload
the kernel moves the bytes itself.

## vfs_lantest

Count is the per-iteration file-operation total the `# Aggregate` block sums.
Reading a directory counts once per entry when each entry is also stat'ed,
and once per pass otherwise.

| afp_lantest test | POSIX calls in the timed region | Count | Netatalk FUSE client path |
| --- | --- | --- | --- |
| Writing one large file | `pwrite` per 1 MiB chunk, `close` | 101 | one `FPWriteExt` per chunk (`max_write` is the server quantum), and `FPCloseFork` at close |
| Reading one large file | `pread` per 1 MiB chunk, `close` | 101 | one `FPReadExt` per request of the kernel's read-ahead: 1 MiB as the dashboard sets it, 128 KiB by default |
| Creating 2000 files | `mknod`, `stat` | 4,000 | `FPCreateFile`, `FPOpenFork`, `FPSetFileDirParms` for the mode, `FPCloseFork` and about three `FPGetFileDirParms`: libfuse turns `mknod` into create plus release; the `stat` is served by the kernel |
| Create 2000 dirs tree | `mkdir` | 2,000 | `FPCreateDir` and `FPSetFileDirParms` for the mode, plus a lookup |
| Open, write 1024 bytes, close | `open`, `pwrite`, `close` | 6,000 | `FPOpenFork`, `FPWriteExt`, `FPCloseFork` |
| Open, read 1024 bytes, close | `open`, `posix_fadvise`, `pread`, `close` | 6,000 | `FPOpenFork`, `FPReadExt`, `FPCloseFork` |
| Copying 1000 files client-side | read a file, create and write another | 6,000 | both fork lifecycles and `FPSetFileDirParms` for the copy's mode; the kernel's capability probe before each write is answered locally |
| Copying 2000 files server-side | `open` x2, `copy_file_range`, `close` x2 | 10,000 | thirteen requests per file: about five `FPGetFileDirParms`, two `FPOpenFork`, `FPCreateFile`, `FPSetFileDirParms` for the mode, `FPReadExt`, `FPWriteExt`, two `FPCloseFork`; the files are below 1 MiB, so the FUSE `copy_file_range` operation copies them through the client, and a whole file of 1 MiB and up, before Netatalk 4.5 with at most 1 GiB in its two forks, goes to a Netatalk server on AFP 3.4 as one `FPCopyFile` |
| Stat 2000 files | `stat` | 2,000 | one `FPGetFileDirParms` per file whose record's parameters have lapsed in the client's cache |
| Enumerate dir with 2000 files | `opendir`, `readdir` with `fstatat` per entry, `closedir` | 2,002 | `FPEnumerateExt2` pages; the per-entry `fstatat` is answered by the kernel's attribute cache, which the preceding stat test refreshed |
| Lock then unlock 2000 open forks | `fcntl` lock and unlock | 4,000 | kernel-local locks; no FUSE lock operation (an SMB mount sends them to the server) |
| Deleting 2000 files | `unlink` | 2,000 | `FPDelete`; the type comes from the record the listing or a lookup left, and a probe asks the server only once its parameters have lapsed |
| Byte-range lock/unlock 2000 ranges | `fcntl` lock and unlock | 4,000 | kernel-local locks |
| Directory cache hits | `stat` per directory and file | 2,020 | `FPGetFileDirParms` once both the kernel's one-second attribute cache and the parameters of the client's record have lapsed |
| Mixed cache operations | `mknod`, `stat`, `stat`, `unlink`; `readdir` every tenth | 2,050 | create with `FPSetFileDirParms` for the mode, lookup, delete |
| Deep path traversal | `stat` per level per walk | 2,000 | kernel dentry cache after the first walk |
| Cache validation | four `stat` per file | 2,000 | kernel attribute cache |

```sh
vfs_lantest -c -n 20 -P /mnt/afpfs > lantest.csv
vfs_lantest -c -n 2 -s 4 -P /tmp/scratch
```

Options: `-c` CSV, `-f 1,3,9` test numbers, `-K` the cache
tests, `-n` iterations (above five the fastest and slowest sample of every
test are dropped), `-q` chunk KiB, `-s` large-file MiB.

## vfs_speedtest

| afp_speedtest operation | POSIX calls in the timed region |
| --- | --- |
| Read | `pread` per chunk of one file, filled before the first run |
| Write | `pwrite` per chunk, the same file rewritten every run, and its `close` |
| Copy | `pread` from Source then `pwrite` to Destination per chunk, and Destination's `close` |
| ServerCopy | `copy_file_range` of Source into a fresh Destination until all of it is copied, and Destination's `close` |

```sh
vfs_speedtest -c -n 20 -f Read,Write,Copy,ServerCopy \
    -z 0.00390625,0.0078125,0.015625,0.03125,0.0625,0.125,0.25,0.5,1,2,4,8,16,32,64,128,256 \
    -P /mnt/afpfs > speedtest.csv
```

Options: `-c` CSV, `-d` one size in MiB (default 64) or `-z` a
sweep in MiB, `-f` operations, `-n` measured runs per size and operation,
`-q` chunk KiB, `-W` warmup runs.

## Run it locally

Docker Desktop's Linux VM has `/dev/fuse`; a native Linux host works the
same. From the netatalk-client checkout, with a netatalk tree exported at
the pinned commit:

```sh
NETATALK_REF=$(sed -n 's/^  NETATALK_REF: //p' .github/workflows/perf.yml)
mkdir -p /tmp/netatalk-perf-base
git -C /path/to/netatalk archive "$NETATALK_REF" | tar -x -C /tmp/netatalk-perf-base
docker build -f /tmp/netatalk-perf-base/distrib/docker/testsuite_deb.Dockerfile \
    --build-arg EXTRA_MESON_ARGS=-Dbuildtype=release \
    -t netatalk-testsuite-perf /tmp/netatalk-perf-base
docker build -f test/perf/base.Dockerfile --build-arg BASE_IMAGE=netatalk-testsuite-perf \
    -t netatalk-client-perf-base .
docker build -f test/perf/Dockerfile --build-arg BASE_IMAGE=netatalk-client-perf-base \
    -t netatalk-client-perf .
mkdir -p results
docker run --privileged --rm -v "$PWD/results:/results" \
    -e AFP_USER=atalk1 -e AFP_PASS=afptest1 -e AFP_GROUP=afpusers \
    -e SHARE_NAME=test1 -e INSECURE_AUTH=1 -e AFP_CNID_TMPFS=1 -e AFP_READ_AHEAD_KB=1024 \
    -e TESTSUITE=lan -e MOUNTS="afp smb" -e AFP_TEST_ITERATIONS=2 -e TEST_FLAGS=-c \
    netatalk-client-perf
perl contrib/scripts/plot_lantest.pl results/lantest-afp.csv -o lantest
perl contrib/scripts/plot_lantest.pl results/lantest-smb.csv -o lantest-smb
```

`TESTSUITE=speed` with `TEST_FLAGS="-c -z 0.00390625,1,16"` runs the
throughput sweep into `results/speedtest-afp.csv` and
`results/speedtest-smb.csv`; `plot_speedtest.pl` draws one chart per CSV,
each with the min–max band of its mount, and with
`--ratio-below results/speedtest-smb.csv` the AFP chart with its ratio to
the SMB run under it. `AFP_TEST_DELAY_MS=1` runs either suite on a link
with a 2 ms round trip. `FLAMEGRAPH=1` writes
`results/flamegraph.svg`. The CIFS mount needs
the host kernel's `cifs` module (`modprobe cifs` on a Linux host). The
password is on the `afpc fs mount` command line inside the container, so use
a throwaway one. The chart scripts need `perl` and `gnuplot`.

## The Samba (SMB) mount

With `smb` in `MOUNTS` the container starts `smbd` on the directory the AFP
volume serves, with the Apple interoperability modules a Mac-serving Samba
uses (`vfs objects = catia fruit streams_xattr`, `ea support = yes`) and
Samba's default locking, oplocks and leases, gives the AFP user the same
password, mounts the share with the kernel CIFS client (`vers=3.1.1`, the
default one-second attribute cache) and runs the same tool with the same
arguments. `smbd` is pinned with `AFP_SERVER_CPUS` like `afpd`. The share
sets `fruit:veto_appledouble = no`: the kernel deletes a file it still holds
by renaming it to a hidden `.__smb` name, which `fruit` refuses by default,
and the delete then fails with an I/O error. On the CIFS mount the lock
tests and ServerCopy reach the server (SMB byte-range locks, a server-side
copy), where the FUSE client keeps locks in the kernel and
copies on a Netatalk server on AFP 3.4 only a whole file of 1 MiB and up,
before Netatalk 4.5 with at most 1 GiB in its two forks, into a file the copy
created.

Any other CIFS or NFS mount on a Linux host takes the same benchmark command
line; the mount line is the mount's own, a CIFS share here:

```sh
mount -t cifs //server/share /mnt/smb -o user=someone,pass=secret,vers=3.1.1
vfs_lantest -c -n 20 -P /mnt/smb > lantest-smb.csv
```

## A link with a round trip

On loopback a reply is back within tens of microseconds, so a run there
shows what the client and the server cost in CPU and little of how many
round trips an operation takes. With `AFP_TEST_DELAY_MS=1` every packet
on the container's loopback interface waits 1 ms (`tc` with `netem`),
which adds 2 ms to each request and its reply on both mounts, about the
round trip of a wireless local network. netem adds the delay alone: it
sets no rate, its queue holds 100,000 packets, so it drops nothing, and
the job's log ends with its counters. The dashboard runs the speedtest
sweep both ways and keeps the two as separate series; the delayed run's
chart and figures fold away below the loopback chart. The CNID store runs
inside `afpd` (`sqlite`), so the two mounts' traffic is all that crosses the
interface. The host kernel needs the `sch_netem` module, which the workflow
loads on the runner. The workflow also raises the runner's receive backlog
(`net.core.netdev_max_backlog`), where the packets queue past netem, from
1,000 to 100,000 packets.

One netem queue serves both directions, and each end's CPU releases the
packets that are due, either end's, and receives those it releases. A burst
the two CPUs release together reaches TCP out of order; a wire delivers in
the order sent. `AFP_LINK_CPU` names one CPU, 0 to 31, to receive every
packet of the delayed link (receive packet steering on `lo`). The workflow
pins the servers to CPU 1 and the client to CPU 2 and names CPU 1: an
end's own CPU adds no hop between CPUs to most packets, a third one adds a
hop to every packet. The job's log ends with the count of segments TCP
received out of order (`TcpExtTCPOFOQueue`).

## Repository settings the dashboard needs

- A `gh-pages` branch and GitHub Pages serving it from `/`; the charts are
  linked as `https://netatalk.github.io/netatalk-client/<dir>/pr-<N>.png`.
- The `AFP_PASSWD` secret: the test user's password, eight characters or
  fewer, as the netatalk repository holds it.
- The packages `netatalk-client-perf` and `netatalk-client-perf-base` set
  to public visibility after the first run, as the netatalk images are.

## Bumping the server

Change `NETATALK_REF` in `.github/workflows/perf.yml` to the new netatalk
commit, any commit on `main`; the next run builds and pushes the base image
for it, with the server at that commit, the newest SQLite release and the
Debian packages of that day.
Every other PR reuses the base, so the server side of both protocols stays
identical across PRs and the PR that moves the pin is the one whose
dashboard shows the server's effect. The base image tag carries the pin and
a hash of `base.Dockerfile`, so a change to that file builds a new base the
same way. The dashboard's 30-PR rolling average absorbs the step within
weeks and its run-baseline column (`Adj Δ%`) cancels a uniform shift.

## Pipelining over a delayed link

`TESTSUITE=pipeline` measures what a window of requests in flight buys over
a link with latency. It follows the server's `distrib/docker/perftest` rig.
Inside one privileged container:

1. afpd starts in the container's root network namespace with the usual
   testsuite configuration.
2. A client network namespace is created, joined to the root namespace by
   a veth pair, with segmentation offloads turned off at both ends, so
   the link carries packets of its MTU, as a wire does.
3. For every delay of `DELAY`, both veth ends get a `tc netem` qdisc that
   adds the one-way delay alone: no rate, and a queue of 100,000 packets,
   so it drops nothing a run sends. `afp_pipeline` runs once in the client
   namespace, in one session. It
   looks up the files `pipeline/f0` to `f63` once each, then for each
   window of `AFP_TEST_WINDOWS` makes `AFP_TEST_ITERATIONS` lookups with
   `FPGetFileDirParms`, keeping up to the window of requests in flight,
   and reads the session socket's `TCP_INFO` around each window.

The runner builds the images, runs the container and draws one chart over
the run's captures, for example for three delays, or for one delay with
more lookups:

- `sh test/perf/run_perftest.sh DELAY=1ms,2ms,5ms`
- `sh test/perf/run_perftest.sh DELAY=2ms ITER=4096`

| Option         | Default            | Meaning                                                 |
| -------------- | ------------------ | ------------------------------------------------------- |
| `TESTSUITE`    | `pipeline`         | the suite; `pipeline` is the only one                   |
| `DELAY`        | `1ms`              | one-way delay asked; comma-separated to sweep           |
| `ITER`         | `1024`             | lookups per window                                      |
| `WINDOWS`      | `1,2,4,8,16,32`    | the windows run                                         |
| `OUTDIR`       | `perftest-results` | host output directory                                   |
| `NETATALK_DIR` | `../netatalk`      | a netatalk checkout holding the commit perf.yml pins    |
| `AFP_PASS`     | made for the run   | the test user's password, eight characters at most      |

Each run writes `pipeline-<delay>.csv`
(`window,lookups,seconds,lookups_per_second`),
`pipeline-<delay>-net.csv` (each window's TCP segments and payload
bytes, sent and received, in all and per lookup, and the round trip in
milliseconds) and `pipeline-<delay>-stderr.log`; the runner then
renders `pipeline.png` with `contrib/scripts/plot_pipeline.pl` and prints
the round trip and the segments and bytes per lookup of every run. The
round trip is the smallest TCP measured on the session (`tcpi_min_rtt`),
which on a virtual machine is longer than twice the delay asked for. The
counts are the timed lookups' own, to the few segments by which TCP's
acknowledgements differ between two windows. A window that fails ends its
run, whose rows hold the windows before it. The container alone takes the
same settings as environment variables (`DELAY`,
`AFP_TEST_ITERATIONS`, `AFP_TEST_WINDOWS`; `TEST_FLAGS` is the mount
suites') and needs `--privileged`, a `/results` mount and the host kernel's
`sch_netem`. No workflow job runs this suite.
