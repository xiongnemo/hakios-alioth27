#!/usr/bin/env python3
"""Documentation/boot-args.md, written from the kernel's sources: every boot argument the kernel reads, where it is
read, and what the comment beside it says.

  tools/bootargs.py              print the reference
  tools/bootargs.py --write      write Documentation/boot-args.md
  tools/bootargs.py --check      fail if Documentation/boot-args.md is not what the sources say (`make check`)

A boot argument is found by its read (PE_parse_boot_argn, PE_parse_boot_arg_str, TUNABLE) in
kernel/overlay and in the lines kernel/patches add. Its description is the comment in the same file that
names it as `name=`: so an argument is documented by writing that comment, once, where the code is.
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OVERLAY = ROOT / 'kernel/overlay'


def overlay_files():
    """(file in the repository, its path in the kernel's tree) for every file the kernel's overlay adds: kernel/overlay,
    and the directories of the top kernel/lib.sh's OVERLAY_PLACES maps into the tree (arch/arm64/kernel, crypto, fs/)"""
    places = [(OVERLAY, '')]
    for repo, tree in re.findall(r'^\s*"([^":]+):([^"]+)"\s*$', (ROOT / 'kernel/lib.sh').read_text(), re.M):
        places.append((ROOT / repo, tree + '/'))
    for base, prefix in places:
        for path in sorted(base.rglob('*')):
            if path.is_file() and not (prefix and path.name in ('README.md', 'Kconfig')):
                yield path, prefix + str(path.relative_to(base))
PATCHES = ROOT / 'kernel/patches'
OUT = ROOT / 'Documentation/boot-args.md'

READ = re.compile(r'(?:PE_parse_boot_argn|PE_parse_boot_arg_str|PE_parse_boot_arg)\(\s*"([A-Za-z0-9_]+)"|'
                  r'TUNABLE(?:_WRITEABLE|_DEV_WRITEABLE|_DT|_STR)?\([^;]*?"([A-Za-z0-9_]+)"')
COMMENT = re.compile(r'/\*.*?\*/', re.S)
SOURCES = ('.c', '.cpp', '.h', '.s', '.m')


def comment_lines(text):
    """The lines of every block comment, without the comment's own marks."""
    lines = []
    for comment in COMMENT.findall(text):
        for line in comment[2:-2].split('\n'):
            lines.append(re.sub(r'^\s*\*? ?', '', line.rstrip()) if line.strip() not in ('', '*') else '')
        lines.append('')
    return lines


def sentence(name, lines, index, rows_end=False):
    """The sentence of comment line `index` (with the lines that carry on its entry) that names `name`;
    `rows_end`: a row of a table of levels ("11  talks APR") is another entry, not more of this one."""
    line = lines[index]
    indent = len(line) - len(line.lstrip())
    text = line.strip()
    for more in lines[index + 1:index + 6]:
        if more.strip() == '' or re.match(r'\s*[A-Za-z0-9_]+=\S', more) or rows_end and re.match(r'\s*\d+\s{2,}\S', more):
            break
        # a table of arguments: its continuation lines are indented further than the entry itself
        if re.match(r'^\s*' + re.escape(name) + r'=\S*\s{2,}', line) and len(more) - len(more.lstrip()) <= indent:
            break
        text += ' ' + more.strip()
    text = re.sub(r'\s+', ' ', text)
    # the sentence that names the argument, and no more
    start = text.find(name)
    before = max(text.rfind('. ', 0, start), text.rfind('): ', 0, start))
    text = text[before + 2 if before >= 0 else 0:].lstrip(': ')
    end = re.search(r'[.;](?= [A-Z(]|$)', text[text.find(name):])
    if end:
        text = text[:text.find(name) + end.end()]
    return re.sub(r'^\(?[Bb]oot-args? ', '', text).strip()


def describe(name, lines):
    """What a comment says of `name=`: from the line that names it to the end of that entry -- the next
    blank line, the next line that starts another argument, or the end of the sentence. With no `name=`
    anywhere, the first sentence that names the argument at all ("held for sound_secs (default 3)")."""
    named = re.compile(r'(?<![\w-])' + re.escape(name) + r'(?:=|\b(?= *(?:\[|:|and\b|,)))')
    best = ''
    for index, line in enumerate(lines):
        match = named.search(line)
        if match is None or '=' not in line[match.start():match.start() + len(name) + 1] and 'oot-arg' not in line:
            continue
        text = sentence(name, lines, index)
        if len(text) > len(best) and len(text) > len(name) + 4:
            best = text
            if 'oot-arg' in line:
                break                   # (a comment written to say what the argument is wins)
    if not best:
        mentioned = re.compile(r'(?<![\w-])' + re.escape(name) + r'(?![\w-])')
        for index, line in enumerate(lines):
            if mentioned.search(line):
                text = sentence(name, lines, index, rows_end=True)
                # (from the clause that names it: not "looked at; held for ...", nor "and the main ...")
                cut = text.rfind('; ', 0, text.find(name))
                text = re.sub(r'^(?:\.\.\. |and |or |then )+', '', text[cut + 2 if cut >= 0 else 0:])
                if len(text) > len(name) + 4:
                    best = text if text.startswith(name) else text[0].upper() + text[1:]
                    break
    return best[:300].rstrip() + ('…' if len(best) > 300 else '')


def collect():
    """{file: {name: description}} over the overlay and the patches' added lines."""
    found = {}
    for path, tree_path in sorted(overlay_files(), key=lambda pair: pair[1]):
        if path.suffix not in SOURCES:
            continue
        text = path.read_text(errors='replace')
        names = [a or b for a, b in READ.findall(text)]
        if names:
            lines = comment_lines(text)
            found[tree_path] = {name: describe(name, lines) for name in sorted(set(names))}
    for patch in sorted(PATCHES.glob('*.patch')):
        file, added = None, {}
        for line in patch.read_text(errors='replace').split('\n'):
            if line.startswith('+++ b/'):
                file = line[6:]
            elif line.startswith('+') and not line.startswith('+++') and file:
                added.setdefault(file, []).append(line[1:])
        for file, lines in added.items():
            text = '\n'.join(lines)
            names = [a or b for a, b in READ.findall(text)]
            if names:
                comments = comment_lines(text)
                found.setdefault(file, {}).update({name: describe(name, comments) for name in sorted(set(names))})
    return found


B = 'bsd/dev/board/'
AREAS = [
    ('Display, graphics and input', ('iokit/Kernel/MiniIOMobileFramebuffer', 'iokit/Kernel/MiniIOSurface', 'iokit/Kernel/BoardGPU',
                                     B + 'adreno', B + 'backlight', B + 'input', B + 'drivers', B + 'goodix', B + 'fts', B + 'ft5x06',
                                     B + 'buttons', B + 'virtio_input', B + 'imu', B + 'slpi', B + 'ssc', B + 'fastrpc', B + 'hid',
                                     'iokit/Kernel/MiniIOHIDResource')),
    ('Power, CPU and temperature', (B + 'cpufreq', B + 'scmi_perf', B + 'ddr', B + 'bench', B + 'thermal', B + 'cputop',
                                    B + 'battery', B + 'rtc', 'iokit/Kernel/BoardBattery', 'osfmk/arm64/cpu_idle', 'osfmk/arm64/psci_smp',
                                    'iokit/Kernel/GenericARMPE', 'iokit/Kernel/IOPMrootDomain')),
    ('Sound, camera, haptics, flashlight', (B + 'adsp', B + 'audio', B + 'sound', B + 'speaker', B + 'guard', B + 'mic',
                                            B + 'virtio_sound', B + 'camera', B + 'haptic', B + 'torch')),
    ('Wi-Fi, Bluetooth and network', (B + 'wifi', B + 'wlfw', B + 'qmi', B + 'lx', B + 'sta', B + 'net', B + 'virtio_net',
                                      B + 'apple80211', B + 'bt_uart', B + 'bt_wcn6750', B + 'bt_host', B + 'mpss', B + 'loc',
                                      'iokit/Kernel/BoardWLAN', 'iokit/Kernel/BoardBluetooth', 'iokit/Kernel/MiniIONetworkStack')),
    ('Storage and file systems', (B + 'ufs', B + 'virtio_blk', B + 'sparse', B + 'image', B + 'apfs_check', 'bsd/miscfs/',
                                  'bsd/dev/memdev', 'bsd/vfs/', 'iokit/Kernel/BoardMedia')),
]
REST = 'Kernel core, processes and diagnostics'


def area_of(file):
    for title, prefixes in AREAS:
        if any(file.startswith(prefix) for prefix in prefixes):
            return title
    return REST


def cell(text):
    return text.replace('|', '\\|') if text else '—'


def render(found):
    total = sum(len(names) for names in found.values())
    bare = sum(1 for names in found.values() for text in names.values() if not text)
    out = ['# Boot arguments',
           '',
           '<!-- GENERATED by tools/bootargs.py from kernel/overlay and kernel/patches: do not edit. `make docs` rewrites it. -->',
           '',
           f'Every boot argument the kernel reads: {total} of them, by the file that reads them. The text is the comment',
           'beside the code, so the file named in each heading has the full explanation.',
           '',
           '- Pass them with `--boot-arg NAME=VALUE` to the boot tool, or in the loader\'s command line.',
           '- An argument that is not given leaves its feature off unless the text says otherwise: drivers of a phone\'s',
           '  hardware do nothing until asked.',
           *([f'- {bare} arguments have no comment naming them yet and show "—".'] if bare else []),
           '- To document an argument, write a comment with `name=` in it next to where it is read, then run `make docs`.',
           '- Apple\'s own boot arguments (`debug=`, `serial=`, `-v` ...) work as in any XNU and are not listed.',
           '']
    out += [
        '## A650 fragment waves',
        '',
        '`metal_fs_wave=256` applies to all processes on A650 by default. Fragment stages of at most 256',
        '32-bit words run in waves of 64. Use `=0` for the compiled width, `=1` for fetch stages only,',
        '`=2` for non-fetch stages, `=3` for both or a larger N for an inclusive word limit.',
        '',
        '## A650 compositor options',
        '',
        'These user-space settings are separate from the kernel count above.',
        'For cover and native routing use `=0` to disable, `=NAME` to select only that process or `=1` for all A650 clients.',
        '',
        '| Option | Default | Action |',
        '| --- | --- | --- |',
        '| `metal_cover` | `backboardd` | Skip draws hidden by a proven overwrite and eligible colour-zero tile loads. |',
        '| `metal_cover_part` | on with cover | Use `metal_cover_part=0` to limit cover to full-pass overwrites. |',
        '| `metal_gmem_native` | `backboardd` | Reconsider native and padded full-screen passes for GMEM. |',
        '| `metal_clear_around=NAME` | on for `backboardd` | A650. `=0` turns it off. Clear only the border of a direct colour target when the first opaque quad proves the interior at submit. `=1` enables all processes. `clear-around:` reports pixels and refusals. |',
        '| `metal_recorder=NAME` | off | A650. `=1` for all clients. A thread of the engine encodes the draws of a long command buffer beside the thread that tells them, and the commit returns once the kernel has the work. Short buffers stay on their caller. `recorder:` every five seconds: hand-ins, draws, the wait of a commit (mean/longest, us), waits given up. |',
        '| `metal_recorder_turn=MS` | 0 | With `metal_recorder`: on and off by turns of this many milliseconds (at most 60000), to compare within one boot. `recorder: turn on= at=` marks each change. |',
        '| `metal_same_probe=N` | off | A650 backboardd only. From heavy submission N in each `gpu_cost_at` / `gpu_cost_next` window record twelve consecutive submissions. `same:` compares private shape inputs without skipping draws. |',
        '| `metal_isam_ssbo=0` | `1` | A650. Buffers a shader only reads go through the texture cache, 3.5 times quicker for scattered reads on the phone. 0 turns it off for every client, a process name keeps it for that one alone. Needs the matching AIR compiler, and each setting has its own shader cache generation. |',
        '| `metal_same_skip=backboardd` | on for `backboardd` | A650 only. `=0` turns it off. Skip matching single-draw private Clear/Store passes after a successful producer on the same queue. `check:backboardd` redraws and rotates through up to six raw UBWC targets per submission. Only diagnostic runs read back data. See `same-skip:`. |',
        '| `metal_same_skip_us=N` | 1000 | Work budget per submission in microseconds (0–2000). Requires `metal_same_skip`. Check mode always redraws and has no time limit. |',
        '| `metal_input_probe=1` | off | A650 backboardd only. With `gpu_cost_at` sample the `metal_glass` heavy submission (default first). Log `inp:` input classes and measured RB pixels of native framebuffer reads. Timing is intrusive. |',
        '| `metal_pass_time` | off | With `gpu_cost_at`, time passes of the Nth backboardd buffer of at least 28000 words per window. `metal_glass` takes precedence. |',
        '| `metal_pass_parts` | off | Set to 1 with `metal_pass_time=N` to read extra phase clocks without adding idle waits. |',
        '| `metal_glass_fold` | off | Use `metal_glass_fold=backboardd` on A650 to specialise the large SDF glass fragment program on verified inline controls. |',
        '| `metal_pass_trim` | off | Use `metal_pass_trim=backboardd` to omit two redundant depth events between eligible small colour passes. |',
        '| `metal_gmem_split` | off | Use `metal_gmem_split=backboardd` to try splitting after the last auxiliary colour use. |',
        '',
        'To restore the previous defaults use `metal_cover=0 metal_gmem_native=0 metal_fs_wave=0` and omit the split trial.',
        'Explicit `metal_gmem_off`, `metal_gmem_draws` or `metal_gmem_cycle` disables native routing and splitting.',
        'Active `metal_merge` or a grid, single or scroll trial excludes splitting. Cover remains independent.',
        'See the [engine policy](../graphics/arcturus/README.md#a650-compositor-options) for the full rules.',
        '']
    out += [
        '## Location and motion (user space)', '',
        '| Argument | Default | Use |', '| --- | --- | --- |',
        '| `location_on=0` | on | In the first start of a fresh data area Location Services are put on once, as the Setup Assistant would. Each application still asks. With `location_on=0` the switch stays as it is. |',
        '| `app_motion=1` | on with `sensors=1` | Applications get `CMDeviceMotion` (attitude, gravity, rotation, calibrated field), fused on the application processor as for a phone without a motion coprocessor. Without it they get none, and Compass has no heading of its own. Build 24B119 only. The home screen is left out. `app_motion=0` leaves it off; written as 1, every program says so on the console. |',
        '| `mag_dial=1` | off | With `slpi_mag=1` on alioth only, Compass can show an approximate magnetic bearing from fresh foreground CoreMotion samples after 0.5 s without device motion. Aim with the top edge when flat or the back when upright. The direction blends from 40 to 60 degrees of tilt. No true north or calibration. |',
        '| `motion_fake=1` | off | Test only. With `sensors=1` iOS gets made-up accelerometer, gyroscope and magnetometer samples of a phone that turns to the left at half a radian a second and nods. A heading that follows falls by 28.6 degrees a second. |',
        '| `mag_trace=1` | off | With `slpi_mag=1`, print aggregate `mag:` diagnostics for HID, locationd and the Compass app. No positions, headings or raw magnetic field values. |', '',
        '## Single rear camera (user space)',
        '',
        'These settings apply to the live IMX582. They do not start the sensor.',
        '',
        '| Argument | Default | Effect |',
        '| --- | --- | --- |',
        '| `cam_noprimary=1` | on | Disable primary capture rectangle changes. Use `cam_noprimary=0` to keep the original preview settings. |',
        '| `cam_noover=1` | off | Disable spatial over-capture at the source only when the preview sink override is active. |',
        '| `cam_ae30=N` | 3 on the live K40 main camera, off elsewhere | On the live K40 IMX582, `1` shortens a settled frame when the exposure fits at 30 fps and up to 16x analog gain. `2` also allows up to 2.25x digital gain to enter the fast mode (2.375x to stay). `3` adjusts the frame period continuously (about 15–30 fps, up to 10% per sensor update, digital gain up to 3.2x). Stills share the preview exposure and can be noisier. Requires a matching kernel. `0` restores the original exposure policy. |',
        '| `cam_43=1` | on | With `alioth_cam=1 cam=5` on K40 offer 4032x3024 stills in the live IMX582 full-sensor FES 30 fps format used by Photo. Keep scaler sizes and explicit wide pools. Use `cam_43=0` for the original 4224x2376 crop. With `cam_zoom=1` the still also reports the crop already applied by the ISP so the graph does not zoom twice. |',
        '| `camera_card=1` | off | Test only. CPU and A650 previews show the same moving grey card, including with `cam_gpu=1`. Check for missing blocks and split bars. Photographs are unchanged. |',
        '| `cam_front=1` | off | K40 with the live main camera (alioth_cam=1 cam=5 alioth_cam_nom=1). Adds the front module (S5K3T2, 2592x1940) as the Camera application\'s front camera. One sensor runs at a time, and the other starts only when the first is put back. The processor draws its pictures. Needs `camera-s5k3t2.tab` from the phone: without it there is no front camera in that run. |',
        '| `cam_wide=1` | off | K40 with the live main camera (alioth_cam=1 cam=5 alioth_cam_nom=1). Adds the ultra-wide module (IMX355, 3280x2464) as a second rear camera, and the Camera application\'s Photo dial has 0.5x, 1x and 2x (2x is the middle of the main sensor, as without it). One sensor runs at a time, and the other starts only when the first is put back. The processor draws its pictures, its focus is fixed, and its lens distortion is not corrected. Goes with `cam_front=1`. Needs `camera-imx355.tab` from the phone: without it there is no 0.5x in that run. `cam_zoom=0` leaves out the 2x button. |',
        '| `video_encoders=0` | on | init mounts nothing over `/System/Library/VideoEncoders`. By default it puts a link to `libhakios-video.dylib` there, read-only and for this boot, under a name VideoToolbox looks for in every program that encodes (`components/camera/src/video_encoder.c`). Without it an application has no HEVC encoder, and its H.264 is made in software. |',
        '| `cam_gpu=1` | on | K40 IMX582 only. A live main camera (alioth_cam=1 cam=5 alioth_cam_nom=1, cam_lens absent or 0) defaults to A650 for 1x/2x 1504x1128 420f live preview. Both use shared table textures. Only 2x reuses adjacent RAW words. A completed late frame is still shown. Eight consecutive misses or more than 20 in the last 60 GPU previews pause GPU use for five seconds. A pre-submit refusal still selects CPU for the stream. Requires matching kernel, capture library and engine. `cam_gpu=0` uses the CPU. `cam_gpu=2` only measures the sensor wait, lease tail, CPU time and frame period. These modes leave exposure and still photos unchanged. |',
        '| `cam_isp4=1` | off | Process 2x2 pixels together for the K40 IMX582 1x PrimaryScaler preview (1504x1128 420f). Keep the original photo path and frame cadence. |',
        '| `cam_noiris=1` | on | The K40 rear camera (`alioth_cam=1 cam=5`) gives stills without the paired movie, so the capture format and the Camera app say that Live Photos are not supported. Without those two words only when asked for. Use `cam_noiris=0` to keep their own answers. |',
        '| `cam_gpu_video=1` | on | With the K40 rear camera (`alioth_cam=1 cam=5`) and `cam_gpu=1`, the A650 also draws the 1920x1080 420v pictures of a movie, at 1x and 2x, into the encoder\'s own pool. Other sizes, a zoom in between and a picture the GPU has no program ready for stay with the processor. Use `cam_gpu_video=0` to draw them all on the processor. |',
        '| `cam_video_avc=1` | on | With the K40 rear camera (`alioth_cam=1 cam=5`), a recording is made in H.264 where CameraUI would take HEVC and the movie output offers both, as Most Compatible in Settings does. HEVC has only a software encoder here, about 1.5 pictures a second at 1080p, and the file came out broken. Photographs and the saved preferences are left alone. Use `cam_video_avc=0` to keep the setting\'s answer. |',
        '| `cam_photo_jpeg=1` | on | The K40 rear camera (`alioth_cam=1 cam=5`) makes JPEG photographs instead of HEIC, as Most Compatible in Settings does, without changing the saved setting. Apple’s software JPEG encoder takes about 0.1 seconds for a 12 megapixel picture, the software HEVC encoder about 1.5 seconds on more than five cores. Files are larger (about 5 MB). Panoramas follow. RAW and movies keep their own choice. Use `cam_photo_jpeg=0` to keep the setting’s answer. Requires the matching kernel and Camera library. |',
        '| `cam_video_drain=1` | off | K40 Camera only. When stopping a graph that delivered H.264 or HEVC to the regular QuickTime movie sink, report queued 720p or 1080p 420v inputs that come after the marker that ends the recording, and are older than 100 ms at stop, as late. Every picture of the recording is encoded, however long it has waited. Preserve compressed data, original timestamps, final 100 ms and the native stop timeout. |',
        '| `cam_video_trace=1` | off | IMX582 movie diagnostics. Once a second, count primary frames, compressor inputs, video samples reaching the QuickTime sink and drop callbacks. Also log encoder selection and the Camera finish result without filenames or sample data. Requires the matching kernel, capture service and Camera library. |',
        '| `cam_photo_trace=1` | off | For up to eight IMX582 stills per process, log elapsed milliseconds at device handoff, arrival at the bypassed GNR node, encoder input to matching output, and CameraUI local persistence. Encoding also reports the capture service’s CPU time (user and system), average cores and overlapping stills, then the finished file: codec, container, what its first bytes say, size, and for JPEG whether a hardware encoder was found. Independent service and app counters. No image data or request identifiers. Requires a kernel that accepts this word and matching capture and Camera libraries. |',
        '| `cam_graph_trace=1` | off | Report IMX582 node and connection state two seconds into each of the first four graph starts. No frame data. |',
        '| `cam_preview_trace=1` | off | Log a bounded sample of preview rectangle and fence requests. |',
        '| `cam_zoom=1` | on | With the K40 rear camera (`alioth_cam=1 cam=5`), in rear Photo mode show 1x full frame and 2x centered digital crop on supported dials. Without those two words only when asked for. Use `cam_zoom=0` to keep the original zoom points, `cam_zoom=2` to trace them without changing them. |',
        '']
    by_area = {}
    for file, names in found.items():
        by_area.setdefault(area_of(file), []).append((file, names))
    for title in [t for t, _ in AREAS] + [REST]:
        if title not in by_area:
            continue
        out += [f'## {title}', '']
        for file, names in sorted(by_area[title]):
            out += [f'### `{file}`', '', '| Argument | What the source says |', '| --- | --- |']
            out += [f'| `{name}` | {cell(text)} |' for name, text in sorted(names.items())]
            out.append('')
    return '\n'.join(out)


def main():
    text = render(collect())
    if '--check' in sys.argv:
        if not OUT.exists() or OUT.read_text() != text:
            print(f'{OUT.relative_to(ROOT)} is not what the sources say: run `make docs`', file=sys.stderr)
            return 1
        print(f'{OUT.relative_to(ROOT)}: up to date')
    elif '--write' in sys.argv:
        OUT.parent.mkdir(exist_ok=True)
        OUT.write_text(text)
        print(f'wrote {OUT.relative_to(ROOT)}')
    else:
        print(text)
    return 0


if __name__ == '__main__':
    sys.exit(main())
