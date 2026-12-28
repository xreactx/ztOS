#!/usr/bin/env python3
"""Edits made in an Android app to a file Files opened there, back in the file.

ztos-waydroid-recover view puts a copy of a file in the link app's files/view
folder and notes in MAP where it came from:

    NAME <tab> ORIGINAL <tab> ORIGINAL'S MTIME_NS <tab> COPY'S MTIME_NS <tab> NOTED (epoch s)

This (root, started by it, one at a time) waits for a copy to be written and
closed (inotify; nothing polls), and puts what it says into the original, as
the original's owner. If the original changed on the ztOS side since it was
copied, it is left alone and the edit goes beside it, "NAME (Android edit).EXT".
Files are said "Saved" in a notice. It stops after a day with nothing noted.
"""
import ctypes
import os
import select
import struct
import subprocess
import sys
import time

MAP = os.environ.get('ZTOS_VIEW_MAP', '/run/ztos-waydroid-view/map')	# (another, to try it)
KEEP_S = 24 * 3600
IN_CLOSE_WRITE, IN_MOVED_TO = 0x8, 0x80


def read_map():
    entries = {}
    try:
        with open(MAP) as f:
            for line in f:
                parts = line.rstrip('\n').split('\t')
                if len(parts) == 5:
                    entries[parts[0]] = [parts[1], int(parts[2]), int(parts[3]), int(parts[4])]
    except (OSError, ValueError):
        pass
    return entries


def write_map(entries):
    tmp = MAP + '.new'
    with open(tmp, 'w') as f:
        for name, (orig, orig_ns, copy_ns, noted) in entries.items():
            f.write('%s\t%s\t%d\t%d\t%d\n' % (name, orig, orig_ns, copy_ns, noted))
    os.chmod(tmp, 0o600)
    os.replace(tmp, MAP)


def notify(uid, title, text, opens=None):
    """Files' notice; with `opens` (a file), tapping it opens that file in its
    app (the shell's notifyf)"""
    path = '/run/user/%d/ztmetro.ctl' % uid
    title = title.replace('|', '/').replace('\n', ' ')[:80]
    if opens and opens.startswith('/') and not any(c in opens for c in '|\n'):
        line = 'notifyf %s|Files|%s|%s\n' % (opens, title, text)
    else:
        line = 'notify Files|%s|%s\n' % (title, text)
    try:
        fd = os.open(path, os.O_WRONLY | os.O_NONBLOCK | os.O_NOFOLLOW | os.O_CLOEXEC)
        try:
            os.write(fd, line.encode())
        finally:
            os.close(fd)
    except OSError:
        pass


def beside(orig):
    """"report.docx" -> "report (Android edit).docx", one not yet there"""
    folder, name = os.path.split(orig)
    stem, dot, ext = name.rpartition('.')
    if not dot or not stem:
        stem, ext = name, ''
    for n in range(1, 100):
        label = ' (Android edit)' if n == 1 else ' (Android edit %d)' % n
        candidate = os.path.join(folder, stem + label + ('.' + ext if ext else ''))
        if not os.path.lexists(candidate):
            return candidate
    return None


def put_back(copy, orig, orig_ns):
    """The copy into the original, as its owner; returns where it went, or None."""
    folder = os.path.dirname(orig)
    try:
        dir_st = os.stat(folder)
        if os.path.realpath(orig) != orig or os.path.islink(orig):
            return None
        st = os.stat(orig)
        target = orig
        if not os.path.isfile(orig) or st.st_mtime_ns != orig_ns:
            target = beside(orig)	# changed here meanwhile: kept as it is
            if not target:
                return None
    except FileNotFoundError:
        target = orig	# gone here: the edit stands in for it
        try:
            dir_st = os.stat(folder)
        except OSError:
            return None
    except OSError:
        return None
    # written by the folder's owner, never root: a new file beside the old
    # one, its mode copied, then put in its place
    script = ('umask 077; cat > "$1.ztos-new" || exit 1; '
              '[ -e "$2" ] && chmod --reference="$2" "$1.ztos-new" 2>/dev/null; '
              'chmod u+rw "$1.ztos-new"; mv -f "$1.ztos-new" "$1"')
    with open(copy, 'rb') as data:
        result = subprocess.run(['sh', '-c', script, '_', target, orig], stdin=data,
                                user=dir_st.st_uid, group=dir_st.st_gid, cwd='/')
    return target if result.returncode == 0 else None


def main():
    if len(sys.argv) != 2 or os.geteuid() != 0:
        print(__doc__)
        return 2
    folder = sys.argv[1]
    libc = ctypes.CDLL(None, use_errno=True)
    fd = libc.inotify_init1(os.O_CLOEXEC)
    if fd < 0 or libc.inotify_add_watch(fd, folder.encode(), IN_CLOSE_WRITE | IN_MOVED_TO) < 0:
        return 1
    while True:
        entries = read_map()
        now = time.time()
        if not any(now - e[3] < KEEP_S for e in entries.values()):
            return 0
        ready, _, _ = select.select([fd], [], [], 3600)
        if not ready:
            continue
        data = os.read(fd, 65536)
        names, i = set(), 0
        while i + 16 <= len(data):
            _wd, _mask, _cookie, length = struct.unpack_from('iIII', data, i)
            names.add(data[i + 16:i + 16 + length].split(b'\0', 1)[0].decode(errors='replace'))
            i += 16 + length
        time.sleep(1)	# (an app that writes in pieces: the last of them)
        entries = read_map()
        changed = False
        for name in names:
            entry = entries.get(name)
            copy = os.path.join(folder, name)
            if not entry:
                continue
            orig, orig_ns, copy_ns, noted = entry
            try:
                st = os.stat(copy)
            except OSError:
                continue
            if st.st_mtime_ns == copy_ns:
                continue	# (the copy as it was put there)
            target = put_back(copy, orig, orig_ns)
            if target:
                # the next save goes where this one went
                entry[0] = target
                try:
                    entry[1] = os.stat(target).st_mtime_ns
                except OSError:
                    pass
                entry[2] = st.st_mtime_ns
                entry[3] = int(time.time())
                notify(os.stat(os.path.dirname(target)).st_uid, os.path.basename(target),
                       'Saved your changes from Android.', target)
            else:
                notify(os.stat(os.path.dirname(orig)).st_uid, os.path.basename(orig),
                       'Your changes in Android could not be saved here.')
            changed = True
        if changed:
            write_map(entries)


if __name__ == '__main__':
    sys.exit(main())
