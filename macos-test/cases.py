#!/usr/bin/env python3
"""What macOS's page cache does with an AFP mount: each line is a fact, not a verdict.
usage: cases.py MOUNT SHARE"""
import mmap, os, subprocess, sys, time, traceback
mnt, share = sys.argv[1:]
N = 300_000
CHUNK = int(os.environ.get('CHUNK', 16384))

def say(what, value): print(f'   {what}: {value}', flush=True)
def which(b, old, new): return 'OLD bytes' if b == old else 'new bytes' if b == new else f'neither ({len(b)} bytes)'
def put(path, data, stamp=None):
    with open(path, 'wb') as f: f.write(data)
    if stamp: os.utime(path, ns=(stamp, stamp))
def read(path):
    fd = os.open(path, os.O_RDONLY)
    try: return pread(fd)
    finally: os.close(fd)
def pread(fd, size=1 << 40):
    # macFUSE's FSKit back end fails reads of 128 KiB and more, a control's too
    out = b''
    while len(out) < size:
        b = os.pread(fd, 16384, len(out))
        if not b: break
        out += b
    return out
def write(fd, data, at):
    for k in range(0, len(data), CHUNK): os.pwrite(fd, data[k:k + CHUNK], at + k)

old, new = b'A' * N, b'B' * N
t = int((time.time() - 3600)) * 10**9

def case0():
    print('1. A reopen after a change on the server that keeps the date and the length (no keep_cache asked)')
    put(share + '/keep', old, t); time.sleep(2)
    say('first read', which(read(mnt + '/keep'), old, new))
    put(share + '/keep', new, t); time.sleep(3)
    say('read again after close and open', which(read(mnt + '/keep'), old, new))
try: case0()
except Exception as e: say('STOPPED', repr(e)); traceback.print_exc(limit=1)

def case1():
    print('2. The same with a new date')
    put(share + '/date', old, t); time.sleep(2)
    read(mnt + '/date'); put(share + '/date', new); time.sleep(3)
    say('read again after 3 s', which(read(mnt + '/date'), old, new))
    time.sleep(70); os.stat(mnt + '/date')
    say('read again after 73 s', which(read(mnt + '/date'), old, new))
    say('the date the mount shows is the server\'s', int(os.stat(mnt + '/date').st_mtime) == int(os.stat(share + '/date').st_mtime))
    put(share + '/date', new + b'C'); time.sleep(75); os.stat(mnt + '/date')
    say('after a change of length, 75 s', len(read(mnt + '/date')))
try: case1()
except Exception as e: say('STOPPED', repr(e)); traceback.print_exc(limit=1)

def case2():
    print('3. A reader that holds the file open while another handle overwrites it')
    put(share + '/held', old, t); time.sleep(2)
    r = os.open(mnt + '/held', os.O_RDONLY)
    pread(r)
    w = os.open(mnt + '/held', os.O_WRONLY)
    say('reader, the writer open', which(pread(r), old, new))
    write(w, new, 0)
    say('reader, after the write', which(pread(r), old, new))
    try:
        m = mmap.mmap(r, N, prot=mmap.PROT_READ); say('mmap beside the writer', which(m[:], old, new)); m.close()
    except OSError as e: say('mmap beside the writer', f'FAILS {e}')
    os.close(w)
    say('reader, the writer closed', which(pread(r), old, new))
    os.close(r)
    r = os.open(mnt + '/held', os.O_RDONLY)
    try:
        m = mmap.mmap(r, N, prot=mmap.PROT_READ); say('mmap after a new open', which(m[:], old, new)); m.close()
    except OSError as e: say('mmap after a new open', f'FAILS {e}')
    os.close(r)
    say('server', which(read(share + '/held'), old, new))
try: case2()
except Exception as e: say('STOPPED', repr(e)); traceback.print_exc(limit=1)

def case4():
    print('5. Files written whole, an append, an overwrite inside pages')
    ok = True
    for size in (1, 4095, 4097, 16385, (1 << 20) - 1, (3 << 20) + 12345):
        data = os.urandom(size); src = '/tmp/src'; put(src, data)
        ok &= subprocess.call(['dd', 'bs=16k', f'if={src}', f'of={mnt}/f{size}'], stderr=subprocess.DEVNULL) == 0
        with open(f'{share}/f{size}', 'rb') as f: ok &= f.read() == data
        ok &= read(f'{mnt}/f{size}') == data
    say('dd, mount and server', ok)
    a = os.open(f'{mnt}/f4097', os.O_WRONLY | os.O_APPEND); os.write(a, b'z' * 5000); os.close(a)
    with open(f'{share}/f4097', 'rb') as f: d = f.read()
    say('append', len(d) == 9097 and d.endswith(b'z' * 5000))
    big = (3 << 20) + 12345
    with open(f'{share}/f{big}', 'rb') as f: want = bytearray(f.read())
    o = os.open(f'{mnt}/f{big}', os.O_WRONLY); write(o, b'x' * 100_000, 1_044_477); os.close(o)
    want[1_044_477:1_144_477] = b'x' * 100_000
    with open(f'{share}/f{big}', 'rb') as f: say('overwrite, server', f.read() == want)
    say('overwrite, mount', read(f'{mnt}/f{big}') == bytes(want))
try: case4()
except Exception as e: say('STOPPED', repr(e)); traceback.print_exc(limit=1)

def case5():
    print('6. One write() of each size through a write-only handle')
    for size in (65536, 131072, 1 << 20):
        data = os.urandom(size); o = os.open(mnt + '/one', os.O_WRONLY | os.O_CREAT | os.O_TRUNC)
        try: n = os.pwrite(o, data, 0); e = ''
        except OSError as x: n = -1; e = str(x)
        try: os.close(o)
        except OSError as x: e += f' close {x}'
        with open(share + '/one', 'rb') as f: say(size, f'returned {n} {e}, server has it: {f.read() == data}')
try: case5()
except Exception as e: say('STOPPED', repr(e)); traceback.print_exc(limit=1)
for f in os.listdir(share): os.unlink(f'{share}/{f}') if os.path.isfile(f'{share}/{f}') else None
