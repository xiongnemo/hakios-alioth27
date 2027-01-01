#!/usr/bin/env python3
"""tools/bootargs.py: an argument is found by its read, described by the comment that names it, and the
committed reference is what the tool writes."""
import importlib.util
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('bootargs', ROOT / 'tools/bootargs.py')
bootargs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bootargs)

SOURCE = '''
/*
 * A driver. Nothing here is done unless a boot-arg asks for it:
 *
 *   torch=1    a look, reading only: the module's type and its registers
 *   torch=2    ... and the light on once
 *   torch_secs=N       how long (default 2)
 *
 * Other text. With rate=N the thing runs at N a second. And more words here.
 */
/* Boot-arg fbtrace=N: log the first N calls of every selector (default 3). Unrelated sentence. */
static TUNABLE(uint32_t, gTrace, "fbtrace", 3);
void init(void) {
	PE_parse_boot_argn("torch", &level, sizeof(level));
	PE_parse_boot_argn("torch_secs", &secs, sizeof(secs));
	PE_parse_boot_arg_str("who", name, sizeof(name));
	if (PE_parse_boot_argn("rate", &rate, sizeof(rate))) { }
}
'''


class Describe(unittest.TestCase):
    def setUp(self):
        self.names = sorted({a or b for a, b in bootargs.READ.findall(SOURCE)})
        self.lines = bootargs.comment_lines(SOURCE)

    def test_every_kind_of_read_is_found(self):
        self.assertEqual(self.names, ['fbtrace', 'rate', 'torch', 'torch_secs', 'who'])

    def test_a_comment_written_for_the_argument(self):
        self.assertEqual(bootargs.describe('fbtrace', self.lines),
                         'fbtrace=N: log the first N calls of every selector (default 3).')

    def test_an_entry_of_a_table_is_its_own_line(self):
        self.assertEqual(bootargs.describe('torch_secs', self.lines), 'torch_secs=N how long (default 2)')
        self.assertTrue(bootargs.describe('torch', self.lines).startswith('torch=1 a look, reading only'))
        self.assertNotIn('torch=2', bootargs.describe('torch', self.lines))

    def test_a_sentence_in_running_text(self):
        self.assertEqual(bootargs.describe('rate', self.lines), 'With rate=N the thing runs at N a second.')

    def test_an_argument_no_comment_names(self):
        self.assertEqual(bootargs.describe('who', self.lines), '')


class Repository(unittest.TestCase):
    def test_the_committed_reference_is_what_the_tool_writes(self):
        self.assertEqual(bootargs.OUT.read_text(), bootargs.render(bootargs.collect()), 'run `make docs`')

    def test_a650_user_space_defaults_are_documented_separately(self):
        reference = bootargs.render(bootargs.collect())
        wave = reference.split('## A650 fragment waves', 1)[1].split('## ', 1)[0]
        for policy in ('`metal_fs_wave=256`', 'all processes', '`=0`', '`=1`', '`=2`', '`=3`'):
            self.assertIn(policy, wave)
        section = reference.split('## A650 compositor options', 1)[1].split('## ', 1)[0]
        for key in ('metal_cover', 'metal_gmem_native'):
            self.assertIn(f'| `{key}` | `backboardd` |', section)
        self.assertIn('| `metal_cover_part` | on with cover |', section)
        for probe in ('metal_pass_time', 'metal_pass_parts', 'metal_pass_trim'):
            self.assertIn(f'| `{probe}` | off |', section)
        self.assertIn('| `metal_gmem_split` | off |', section)
        self.assertIn('`metal_cover_part=0`', section)
        self.assertIn('`metal_cover=0 metal_gmem_native=0 metal_fs_wave=0`', section)
        for policy in ('`backboardd`', '`=NAME`', '`=0`', '`=1`', '`metal_gmem_off`', '`metal_merge`'):
            self.assertIn(policy, section)

    def test_camera_options_survive_regeneration_without_kernel_reads(self):
        # Neither --check nor a comparison to the checked-in file catches a deletion
        # from both the generator and the reference. These are read in user space.
        section = bootargs.render({}).split('## Single rear camera (user space)', 1)[1].split('## ', 1)[0]
        for name, default in (('cam_noprimary', 'on'), ('cam_noover', 'off'), ('cam_noiris', 'on'), ('cam_isp4', 'off'), ('cam_gpu', 'on'),
                              ('cam_preview_trace', 'off'), ('cam_photo_trace', 'off'), ('cam_photo_jpeg', 'on'), ('cam_gpu_video', 'on'), ('cam_video_avc', 'on'), ('cam_zoom', 'on'), ('cam_43', 'on')):
            row = f'| `{name}=1` | {default} |'
            self.assertEqual(section.count(row), 1, name)
        for option in ('`cam_gpu=0`', '`cam_gpu=2`', '`cam_noprimary=0`', '`cam_noiris=0`', '`cam_zoom=0`', '`cam_zoom=2`', '`cam_43=0`', '`cam_photo_jpeg=0`', '`cam_gpu_video=0`', '`cam_video_avc=0`'):
            self.assertIn(option, section)

    def test_alioth_automatic_scanout_and_manual_switches(self):
        arg = bootargs.collect()['iokit/Kernel/MiniIOMobileFramebuffer.cpp']['fb_ubwc']
        for policy in ('fb_ubwc=0', 'omitted', '=1', '=2', '60 Hz', 'verified 120 Hz', 'four direct slots', 'matching loader and engine'):
            self.assertIn(policy, arg)

    def test_the_arguments_of_the_newer_drivers_are_described(self):
        found = bootargs.collect()
        for file, name in (('bsd/dev/board/backlight.c', 'backlight'), ('bsd/dev/board/thermal.c', 'thermal'),
                           ('bsd/dev/board/thermal.c', 'th_trip')):
            self.assertTrue(found[file][name], f'{name} in {file} has no description')


if __name__ == '__main__':
    unittest.main(argv=sys.argv[:1])
