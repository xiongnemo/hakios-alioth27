"""What a board leaves out of the RAM image besides mkimage26.py's own --prune (mkimage26.py --leave-out FILE).

A system image started from RAM goes to the phone in one download, which ends at 4 GiB - 1. What does not fit is a matter
of the board: a phone without a Neural Engine has no use for that engine's programs, one with 6 GB leaves out more. FILE has
one rule a line, '#' starts a comment:

  NAME          an application: Applications/NAME.app or private/var/staged_system_apps/NAME.app, with all that is in it
  path:PREFIX   everything under PREFIX/, a path of the image
  ext:.EXT      every file whose name ends in .EXT

Before anything is placed, the build stops when something that stays would miss what goes: a launchd job whose program is
in it, a Mach-O that loads or re-exports a library from it or has an rpath there, a symbolic link that leads there. Files
an ext: rule takes are data, and only counted.
"""
import os
import plistlib
import struct

LOADS = {0xc: 'loads', 0x80000018: 'loads weakly', 0x8000001f: 're-exports', 0x80000023: 'loads upward', 0x20: 'loads lazily'}
LC_RPATH = 0x8000001c
STAGED = 'private/var/staged_system_apps'


def macho_refs(path):
    """[(how, path)] of the libraries and rpaths every slice of a Mach-O names; [] for any other file"""
    refs = []
    try:
        with open(path, 'rb') as f:
            head = f.read(4096)
            if len(head) < 32:
                return refs
            magic, = struct.unpack_from('>I', head)
            if struct.unpack_from('<I', head)[0] in (0xfeedfacf, 0xfeedface):
                slices = [0]
            elif magic in (0xcafebabe, 0xcafebabf):
                count, = struct.unpack_from('>I', head, 4)
                step, form = (32, '>Q') if magic == 0xcafebabf else (20, '>I')
                if count > 16:                  # (a Java class has the same first word)
                    return refs
                slices = [struct.unpack_from(form, head, 16 + i * step)[0] for i in range(count)]
            else:
                return refs
            for start in slices:
                f.seek(start)
                header = f.read(32)
                if len(header) < 32 or struct.unpack_from('<I', header)[0] not in (0xfeedfacf, 0xfeedface):
                    continue
                count, size = struct.unpack_from('<II', header, 16)
                f.seek(start + (32 if struct.unpack_from('<I', header)[0] == 0xfeedfacf else 28))
                commands, at = f.read(size), 0
                for _ in range(count):
                    if at + 12 > len(commands):
                        break
                    command, length = struct.unpack_from('<II', commands, at)
                    if command in LOADS or command == LC_RPATH:
                        name, = struct.unpack_from('<I', commands, at + 8)
                        text = commands[at + name:at + length].split(b'\0')[0].decode('utf-8', 'replace')
                        refs.append(('has an rpath to', text) if command == LC_RPATH else (LOADS[command], text))
                    at += max(length, 8)
    except OSError:
        pass
    return refs


class LeaveOut:
    def __init__(self, text, root):
        self.root, self.applications, self.paths, self.extensions, self.absent = root.rstrip('/'), {}, [], [], []
        self.tally = {}
        for number, line in enumerate(text.splitlines(), 1):
            rule = line.split('#', 1)[0].strip()
            if not rule:
                continue
            kind, colon, value = rule.partition(':')
            if not colon:
                name = rule[:-4] if rule.endswith('.app') else rule
                if '/' in name or name in ('.', '..'):
                    raise ValueError(f'line {number}: {rule}: an application is named without its directory')
                places = [f'{self.root}/{base}/{name}.app' for base in ('Applications', STAGED)]
                place = next((p for p in places if os.path.isdir(p)), None)
                if place:
                    self.applications[name] = place
                else:
                    self.absent.append(name)
            elif kind == 'path' and value.strip('/ ') and '..' not in value.split('/'):
                self.paths.append(value.strip('/ ') + '/')
            elif kind == 'ext' and value.strip().startswith('.') and len(value.strip()) > 1:
                self.extensions.append(value.strip().lower())
            else:
                raise ValueError(f'line {number}: {rule}: NAME, path:PREFIX or ext:.EXT')
        # what goes, as the phone names it: an application of staged_system_apps is in /Applications there as well
        device = ['/' + p for p in self.paths]
        for name, place in self.applications.items():
            rel = place[len(self.root):]
            device += [rel + '/', f'/Applications/{name}.app/']
            if rel.startswith('/private/var/'):
                device.append(rel[len('/private'):] + '/')
        self.device = tuple(sorted(set(device)))
        self.sources = tuple(p + '/' for p in self.applications.values()) + tuple(f'{self.root}/{p}' for p in self.paths)

    def rule(self, rel):
        """the rule that takes this path of the image, or None"""
        if rel.startswith('Applications/') and rel.split('/')[1].endswith('.app') and \
                rel.split('/')[1][:-len('.app')] in self.applications:
            return rel.split('/')[1]
        for prefix in self.paths:
            if rel.startswith(prefix):
                return 'path:' + prefix.rstrip('/')
        for extension in self.extensions:
            if rel.lower().endswith(extension):
                return 'ext:' + extension
        return None

    def takes(self, rel, source):
        """whether this file is left out; counted for summary()"""
        rule = self.rule(rel)
        if rule is None:
            return False
        files, size = self.tally.get(rule, (0, 0))
        try:
            size += os.path.getsize(source)
        except OSError:
            pass
        self.tally[rule] = (files + 1, size)
        return True

    def gone(self, target):
        return bool(self.device) and (target.rstrip('/') + '/').startswith(self.device)

    def missed(self, tops, jobs=None):
        """what stays and needs something that goes: a sentence each. tops: [(directory, its path on the phone)]"""
        found = []
        for name in sorted(os.listdir(jobs)) if jobs else ():
            if name.endswith('.plist'):
                with open(os.path.join(jobs, name), 'rb') as f:
                    job = plistlib.load(f)
                program = job.get('Program') or (job.get('ProgramArguments') or [''])[0]
                if program and self.gone(program):
                    found.append(f'the job {name} runs {program}')
        for top, on_phone in tops:
            for directory, names, files in os.walk(top):
                if (directory + '/').startswith(self.sources):
                    names[:] = []
                    continue
                for name in files + [d for d in names if os.path.islink(os.path.join(directory, d))]:
                    path = os.path.join(directory, name)
                    here = f'{on_phone.rstrip("/")}/{os.path.relpath(path, top)}'
                    if os.path.islink(path):
                        target = os.readlink(path)
                        if target.startswith(top + '/'):        # (a link unpacked with the computer's path in it)
                            target = on_phone.rstrip('/') + target[len(top):]
                        if not target.startswith('/'):
                            target = os.path.normpath(os.path.join(os.path.dirname(here), target))
                        if self.gone(target):
                            found.append(f'{here} is a link to {target}')
                        continue
                    for how, target in macho_refs(path) if os.path.isfile(path) else ():
                        for prefix in ('@executable_path/', '@loader_path/'):
                            if target.startswith(prefix):
                                target = os.path.normpath(os.path.join(os.path.dirname(here), target[len(prefix):]))
                        if target.startswith('/') and self.gone(target):
                            found.append(f'{here} {how} {target}')
        return found

    def summary(self):
        lines = [f'  {rule:<66} {files:6} files {size / 1e6:8.1f} MB' for rule, (files, size) in
                 sorted(self.tally.items(), key=lambda item: -item[1][1])]
        total = sum(size for _, size in self.tally.values())
        return '\n'.join(lines + [f'  left out by the board: {sum(n for n, _ in self.tally.values())} files, '
                                  f'{total / 1e6:.1f} MB before compression'])
