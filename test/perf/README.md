# Mount benchmarks

`test/perf/` measures a filesystem client end to end: a server, a mount of
one of its volumes, and a benchmark issuing POSIX file operations on the
mount. The two tools know nothing about the protocol behind the mount, so the
same binaries measure the Netatalk FUSE client, a CIFS mount of a Samba share,
an NFS mount or a local directory. The performance dashboard runs them in one
privileged container on loopback, first against the Netatalk (AFP) FUSE mount
and then against the Samba (SMB) CIFS mount of the same directory. On a macOS
runner it runs `vfs_speedtest` on this client's mount beside a mount by Apple's
AFP client.

## Pieces

- `vfs_lantest.c`: the `afp_lantest` test set as POSIX calls. Same test
  names, order, geometry, statistics and CSV columns, the times to the
  microsecond, so the chart and history scripts read its output.
- `vfs_speedtest.c`: the `afp_speedtest` Read, Write, Copy and ServerCopy
  sweeps as POSIX calls, same runs, warmup, statistics and CSV layout.
- `vfs_common.[ch]`: checked file operations, zeroed buffers, the timer
  and fatal-error cleanup, shared by both.
- `test_vfs_lantest.t`, `test_vfs_speedtest.t`: the `meson test` checks of
  the CSV layouts and of the cleanup, on a temporary directory.
- `base.Dockerfile`: the Netatalk Debian testsuite image (server, entrypoint)
  plus the newest SQLite release, Samba, the CIFS mount helper, libfuse and
  the flamegraph tools, built once per pinned netatalk commit and content of
  this file.
- `Dockerfile`: that base plus this tree's client and tools, built per PR.
- `entrypoint.sh`: starts the server, delays the loopback link when asked,
  mounts over AFP and, when asked, over SMB, runs one tool per mount into
  `/results`, profiles `afpfsd` when asked.
- `macos_speedtest.sh`: the run on macOS, see "macOS, beside Apple's AFP
  client" below.
- `count_segments.sh`: counts the TCP segments of a file to and from the
  server, on both systems, see "TCP segments of a file" below.
- `.github/workflows/perf.yml`: the dashboard. One build job, four
  benchmark jobs (latency charts, the throughput charts on loopback as it
  is and at a 2 ms round trip, flamegraph), and one job that merges the
  metrics into `perf-history/history.yml` on `gh-pages` and posts the
  comment. Beside them the macOS job, which is `macos.yml`'s, and one job
  that adds its results later, see "The history and the comment" below. The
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
  ratio columns and figures; `publish_history.sh` beside it: runs the merge
  on the fresh history and publishes it; `update_dashboard.js`: puts the
  macOS part into the comment; `.github/actions/publish-gh-pages`: publishes
  a chart as `<dir>/pr-<N>.<ext>` on `gh-pages`. The dashboard needs
  nothing from the netatalk repository beyond the server image.

The tools are built by meson with `-Dwith-testsuite=true`, the flag
the Netatalk server uses for its own test suite, and installed beside the other
netatalk-client programs, with the manual pages `vfs_lantest(1)` and
`vfs_speedtest(1)`. On Linux it builds both, on macOS `vfs_speedtest` alone.

## Data I/O

The tools open their files as a program does, so a transfer takes the path
a copy or an editor takes: the kernel's page
cache and read-ahead, and whatever the client behind the mount holds or
asks ahead. Two rules keep the kernel's cache from answering for the
filesystem. A timed write ends with the file's `close`, which sends what
the kernel or the client still holds. A timed read starts after
`posix_fadvise(POSIX_FADV_DONTNEED)` has dropped the file's cached pages. On
macOS `msync(MS_INVALIDATE)` on a mapping of the file drops them.

The dashboard raises the AFP mount's read-ahead to 1 MiB as root, from
`AFP_READ_AHEAD_KB` in `.github/workflows/perf.yml`. A read then reaches
the client in requests of 1 MiB. Linux before 7.3, which the runners run,
reads a FUSE file in 128 KiB by default, and only root may raise that. The
kernel CIFS client sets its mount's read-ahead to twice its 4 MiB `rsize`.

`copy_file_range()` stands in for the server-side copies: an SMB3 server
runs it as a server-side copy, an NFS 4.2 server as a COPY, a FUSE daemon
through its `copy_file_range` operation when it has one; without an offload
the kernel moves the bytes itself. macOS does not have the call, so ServerCopy
does not run there.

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
the job's log has its counters after the sweep. The dashboard runs the speedtest
sweep both ways and keeps the two as separate series; the delayed run's
chart and figures fold away below the loopback chart. The CNID store runs
inside `afpd` (`sqlite`), so the two mounts' traffic is all that crosses the
interface. The host kernel needs the `sch_netem` module, which the workflow
loads on the runner. The workflow also raises the runner's receive backlog
(`net.core.netdev_max_backlog`), where the packets queue past netem, from
1,000 to 100,000 packets.

Both ends' CPUs release packets from the one netem queue, so a burst can
reach TCP out of order, which a wire does not do. `AFP_LINK_CPU` names the one
CPU, 0 to 31, that receives them all; the workflow names the servers', CPU 1.
Beside those counters the log has the segments received out of order
(`TcpExtTCPOFOQueue`).

## TCP segments of a file

A sweep's times depend on the runner's speed. What a file takes on the wire
does not, so a count shows a change in the client's sends that the times
hide. With `AFP_COUNT_SEGMENTS=1`, as in the 2 ms job, the container mounts
both volumes once more after the suite, over a loopback with an MTU of 1,500
and no offloads, which carries the segments that a wire would.
`count_segments.sh` then writes a file of 256 MiB and reads another, and
`tcpdump` counts the segments with data that go the file's way.

A MiB needs 724.2 full segments of 1,448 bytes. A short one holds fewer, and
each request has at least one, its last, unless the next request follows in
the same segment. The comment shows both counts per MiB with their history and
their ratio to the SMB mount.

## macOS, beside Apple's AFP client

`macos.yml` builds this client and Netatalk on a macOS runner and runs the FSKit
mount tests. Then `macos_speedtest.sh` mounts a volume twice as a guest: with this
client through macFUSE's FSKit back end, and with `mount_afp`. Both stay mounted.
The volume is on a RAM disk, as a sweep writes some 40 GiB, so the speed of a hosted
runner's disk stays out of the figures. dummynet adds 1 ms each way on the server's
port, as netem does in the container.

The sweep is the container's without ServerCopy. Each size and operation runs on
one mount and then on the other. The one that is first changes each time, so a
change in the runner's speed slows both alike. The ratio Netatalk-client/Apple is
above 1.00 where this client was faster.

A hosted runner starts the job's programs in macOS's class "utility", at priority
20 where a user's have 31. macOS puts such a program to sleep for 40 ms when it
uses a device that a program of a higher class has just used. Every macOS job
switches that off as it starts (`debug.lowpri_throttle_enabled=0`), as a user's
programs never wait like that. Nothing switches it on again, as the runner is gone
after the job. It restores what a user has, and is no setting for a user to copy.
The step's log has the setting, and the class and the I/O tier of the programs.

The write figures rest on `close` returning only once the server has every byte.
The script checks that on both mounts before the sweep, with 20 ms added each way,
and stops where it does not hold.

Before every turn the script times five TCP connects, which shows the round trip.
It also counts the turns of Apple's client in which macFUSE's file system
extension used the CPU. The extension can go on working after heavy writes, and
that slows Apple's client. And it counts the runs that stalled: over three times
the median of their size and operation, and 10 ms beyond it. One of them moves
the mean of 20 runs, which the tables show. The step's log has all three.

A turn that fails runs once more on a new mount, and its first try adds no
figures. Apple's client can lose its session in a sweep, and then does not get it
back. The step's log says how many turns ran again. It has what waited on the
server's connections in such a turn, and where the server's processes were. It
ends with what the sweep added to TCP's statistics and with dummynet's counters: a
link that loses or reorders packets shows there.

A step of its own then makes both mounts again at an MTU of 1,500 and counts each
client's TCP segments, as above. It has five minutes, as macFUSE can take very
long to unmount a volume after heavy writes.

A hosted runner can't load macFUSE's kernel extension, so the figures are FSKit's.

## The history and the comment

`perf-history/history.yml` on `gh-pages` holds a series for each metric, with
one value a pull request: its newest. The averages in the comment take the
newest 30 values of a series, and the file keeps 100. A trend chart leaves out a
series that the newest three pull requests lack, as after a test was renamed.

Every run of every pull request writes that file, and the runs overlap. So
`publish_history.sh` merges on the fresh file and pushes, and where another run
was first it starts over, up to ten times. git never merges the file. It
depends on the values alone, whatever the order of the merges: the series are
sorted by name, the values by the time of their commit's push and by pull
request, and a merge replaces an older value of its own pull request and deletes
nothing else.

GitHub's macOS runners are often busy. The comment appears as soon as the Linux
jobs are done, with a line in place of the macOS part. When the macOS job ends,
`macos-dashboard` merges its sections, draws their charts and puts the part into
the comment, if that is still the comment of the same commit. A newer push ends
the whole run, its waiting macOS job too.

GitHub cancels a job that has had no runner for 15 minutes or more, so in a
shortage the macOS figures do not come by themselves. The part then links the run,
where "Re-run failed jobs" tries again, as after a macOS job that failed.

So a pull request can lack macOS figures. Its macOS series then have no value
for it, and no run of another section ages them. The trend chart of the macOS
part has the pull requests of the Linux sweep on its axis: one without macOS
figures keeps its place, and the lines go from the nearest point to the next.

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

The server on macOS has a pin of its own: `NETATALK_REF` in
`.github/workflows/macos.yml`.
