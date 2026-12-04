# Reporting Bugs

This quick document describes how to gather debugging information for Netatalk Client.

Thank you for contributing to the project by submitting a bug report!  This
software's quality is heavily influenced by reported bugs.  We will help
you as best we can.

When ready, file an issue ticket in this project with a description
of the problem, the command you ran and what it printed.

## A slow or stuck client

Run `netatalk-client-diag` as root on the machine that mounts the volume,
while the client is slow:

    sudo netatalk-client-diag -m /path/to/mountpoint

Do what is slow, then press Enter.  To capture one command, give it after
`--`, and it runs as you:

    sudo netatalk-client-diag -m /path/to/mountpoint -- ls -l /path/to/mountpoint/folder

For `afpcmd`, leave `-m` out; the capture covers its daemon too.  Where
`afpcmd` has not run yet and nothing is mounted, no client daemon runs for
the tool to find: add `-l`, which starts the capture before the first
connection:

    sudo netatalk-client-diag -l -- afpcmd afp://server/volume

The tool captures the AFP traffic, reads the client daemons' counters before
and after, and writes reports of where the time went.  It prints the name of
one file to attach to the issue, `netatalk-client-diagnostics-<date>.tar.gz`.

- The reports hold no file, folder, volume, server, user or host name and no
  address: names read as tokens or numbers, and the tool checks the reports
  for any it missed before it packs them.
- The raw capture and the daemons' status stay on your machine, in a folder
  that only root can read.

With `-t` the tool also traces the client daemon it follows, on Linux with
`bpftrace` and on FreeBSD with DTrace.  See
[netatalk-client-diag](netatalk-client-diag.8.html) for the options, and for
marking the phases of a longer run.

## A debug log

A problem that is not about speed may need the daemons' debug log.  A
daemon's log level is set when it starts, so stop the daemons, start the
manager in debug mode, then mount again:

    afpc fs unmount /path/to/mountpoint
    afpc fs exit
    afpfsd --debug --manager > my_debug_log 2>&1 &
    afpc fs mount ...

Repeat what causes the problem, then stop the manager with `afpc fs exit`.

The debug log holds file names, the server's name and your user name.  Read
it before you send it, and remove what you do not want to share.
