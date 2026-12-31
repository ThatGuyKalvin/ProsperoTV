#!/usr/bin/env python3
# ps5-native-app-boilerplate - Host tooling regression tests.
# Copyright (C) 2026 BlackBearReloaded
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Exercises identity initialization and deployment resolution without a console.

import hashlib
import json
import os
import platform
from pathlib import Path
import re
import shutil
import shlex
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
TITLE_ID = json.loads((ROOT / "sce_sys/param.json").read_text(encoding="utf-8"))["titleId"]


class ToolTests(unittest.TestCase):
    LAYERS = """scan tv
include-path .
layers ui model store
ui -> model store
model -> store
"""

    def run_layers(self, files, config):
        with tempfile.TemporaryDirectory() as directory:
            tree = Path(directory)
            for name, text in files.items():
                (tree / name).parent.mkdir(parents=True, exist_ok=True)
                (tree / name).write_text(text, encoding="utf-8")
            (tree / "layers.txt").write_text(config, encoding="utf-8")
            return subprocess.run(
                [sys.executable, str(ROOT / "opengl-ui/tools/check-layers.py"),
                 "--root", directory, "--config", str(tree / "layers.txt")],
                capture_output=True, text=True, timeout=30)

    def check_layers(self, files, extra=""):
        stems = dict.fromkeys(Path(n).stem for n in files)
        modules = "".join(f"{stem} {stem.split('_')[0]}\n" for stem in stems)
        return self.run_layers({f"tv/{n}": t for n, t in files.items()}, self.LAYERS + modules + extra)

    # Module names start with their layer: store_a.hpp is in store.
    def test_new_violation_fails(self):
        result = self.check_layers({"store_a.hpp": '#include "tv/ui_a.hpp"\n', "ui_a.hpp": "", "model_a.hpp": ""})
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("store_a.hpp -> ui_a.hpp not allowed: store_a.hpp:1 (store -> ui)", result.stderr)

    def test_allowed_edge_passes(self):
        files = {"ui_a.cpp": '#include "tv/model_a.hpp"\n#include <vector>\n#include "kit/x.hpp"\n',
                 "model_a.hpp": '#include "store_a.hpp"\n', "store_a.hpp": "",
                 "store_b.hpp": '#include "tv/ui_a.cpp"\n'}
        result = self.check_layers(files, "allow store_b.hpp -> ui_a.cpp x1  # test\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("Layers passed", result.stdout)

    def test_count_must_shrink(self):
        files = {"store_a.hpp": "", "model_a.cpp": "",
                 "store_b.cpp": '#include "tv/model_a.cpp"\n'}
        result = self.check_layers(files, "allow store_b.cpp -> model_a.cpp x2  # test\n")
        self.assertEqual(result.returncode, 1)
        self.assertIn("x2, the tree has x1; lower the count to x1", result.stderr)
        files["store_b.cpp"] *= 3
        result = self.check_layers(files, "allow store_b.cpp -> model_a.cpp x2  # test\n")
        self.assertEqual(result.returncode, 1)
        self.assertIn("store_b.cpp -> model_a.cpp x3, allowed x2", result.stderr)

    def test_stale_allowance_fails(self):
        files = {"store_a.hpp": "", "model_a.hpp": ""}
        result = self.check_layers(files, "allow store_a.hpp -> model_a.hpp x1  # gone\n")
        self.assertEqual(result.returncode, 1)
        self.assertIn("the tree has x0; lower the count: remove the line", result.stderr)
        result = self.check_layers({"model_a.hpp": '#include "tv/store_a.hpp"\n', "store_a.hpp": ""},
                                   "allow model_a.hpp -> store_a.hpp x1  # now allowed\n")
        self.assertEqual(result.returncode, 1)
        self.assertIn("lower the count", result.stderr)

    def test_new_cycle_fails(self):
        files = {"store_a.hpp": "", "store_a.cpp": '#include "tv/store_b.hpp"\n',
                 "store_b.hpp": '#include "tv/store_a.hpp"\n', "store_c.hpp": '#include "tv/store_b.hpp"\n'}
        result = self.check_layers(files)
        self.assertEqual(result.returncode, 1)
        self.assertIn("new cycle between store_a store_b: store_a.cpp:1 -> store_b.hpp; "
                      "store_b.hpp:1 -> store_a.hpp", result.stderr)
        result = self.check_layers(files, "cycle-allowed store_a store_b store_c  # wrong members\n")
        self.assertEqual(result.returncode, 1)
        self.assertIn("new cycle between store_a store_b:", result.stderr)
        self.assertIn("is no longer a cycle as listed", result.stderr)

    def test_allowed_cycle_passes(self):
        files = {"store_a.cpp": '#include "tv/store_b.cpp"\n', "store_b.cpp": '#include "tv/store_a.cpp"\n'}
        result = self.check_layers(files, "cycle-allowed store_b store_a  # kept\n")
        self.assertEqual(result.returncode, 0, result.stderr)
        result = self.check_layers(files, "cycle-allowed store_b store_a\n")
        self.assertEqual(result.returncode, 2)
        self.assertIn("needs a '# reason'", result.stderr)

    def test_forbidden_symbol_fails(self):
        source = ('// tr( in a comment\nconst char *s = "tr(";\nint x = str(1);\n'
                  'auto t = tr("Saved");\nvoid f() { iptv_ime_open(); }\nauto u = tr ("A") + tr\n("B") + str (2);\n')
        forbid = "forbid tr( store\nforbid iptv_ime_ store\n"
        result = self.check_layers({"store_a.cpp": source, "model_a.cpp": source}, forbid)
        self.assertEqual(result.returncode, 1)
        self.assertIn("store_a.cpp -> tr( not allowed: store_a.cpp:4 ('tr(' in store); "
                      "store_a.cpp:6 ('tr(' in store); store_a.cpp:6 ('tr(' in store)", result.stderr)
        self.assertIn("store_a.cpp -> iptv_ime_ not allowed: store_a.cpp:5", result.stderr)
        self.assertNotIn("model_a.cpp", result.stderr)
        result = self.check_layers({"store_a.cpp": source},
                                   forbid + "allow store_a.cpp -> tr( x3  # 2d\nallow store_a.cpp -> iptv_ime_ x1  # 2d\n")
        self.assertEqual(result.returncode, 0, result.stderr)

    # The project's own rule, not one made up here.
    def test_wording_in_a_store_file_fails(self):
        config = (ROOT / "opengl-ui/tools/layers.txt").read_text(encoding="utf-8")
        rule = next(line for line in config.splitlines() if line.startswith("forbid tr( "))
        files = {"store_a.cpp": 'auto t = tr("Saved");\n', "ui_a.cpp": 'auto t = tr("Saved");\n'}
        result = self.check_layers(files, "layers net domain\n" + rule + "\n")
        self.assertEqual(result.returncode, 1)
        self.assertIn("store_a.cpp -> tr( not allowed: store_a.cpp:1 ('tr(' in store)", result.stderr)
        self.assertNotIn("ui_a.cpp", result.stderr)

    def test_forbidden_symbol_in_one_module(self):
        files = {"model_a.cpp": 'auto t = tr("A");\n', "model_b.cpp": 'auto t = tr("B");\n'}
        result = self.check_layers(files, "forbid tr( model_a\n")
        self.assertEqual(result.returncode, 1)
        self.assertIn("model_a.cpp -> tr( not allowed: model_a.cpp:1 ('tr(' in model_a)", result.stderr)
        self.assertNotIn("model_b.cpp", result.stderr)
        result = self.check_layers(files, "model_* model\nforbid tr( model_c\n")
        self.assertEqual(result.returncode, 1)
        self.assertIn("forbid names module 'model_c', which has no files", result.stderr)
        result = self.check_layers(files, "forbid tr( other\n")
        self.assertEqual(result.returncode, 2)
        self.assertIn("neither a layer nor a listed module", result.stderr)

    def test_three_module_cycle_and_sibling_include(self):
        files = {"store_a.hpp": '#include "store_b.hpp"\n', "store_b.hpp": '#include "store_c.cpp"\n',
                 "store_c.cpp": '#include "tv/store_a.hpp"\n'}
        result = self.check_layers(files)
        self.assertEqual(result.returncode, 1)
        self.assertIn("new cycle between store_a store_b store_c: store_a.hpp:1 -> store_b.hpp; "
                      "store_b.hpp:1 -> store_c.cpp; store_c.cpp:1 -> store_a.hpp", result.stderr)
        result = self.check_layers(files, "cycle-allowed store_a store_b  # too few\n")
        self.assertEqual(result.returncode, 1)
        self.assertIn("new cycle between store_a store_b store_c", result.stderr)
        self.assertEqual(self.check_layers(files, "cycle-allowed store_c store_a store_b  # all\n").returncode, 0)

    def test_angle_include_skips_its_own_folder(self):
        quoted = self.check_layers({"store_a.hpp": '#include "ui_a.hpp"\n', "ui_a.hpp": ""})
        self.assertIn("store_a.hpp -> ui_a.hpp not allowed: store_a.hpp:1", quoted.stderr)
        self.assertEqual(self.check_layers({"store_a.hpp": "#include <ui_a.hpp>\n", "ui_a.hpp": ""}).returncode, 0)

    def test_module_without_layer_fails(self):
        result = self.run_layers({"tv/a.hpp": "", "tv/b.hpp": ""}, self.LAYERS + "a store\n")
        self.assertEqual(result.returncode, 1)
        self.assertIn("b.hpp: module 'b' has no layer", result.stderr)

    def test_two_files_with_one_name_fail(self):
        result = self.run_layers({"a/x.hpp": "", "b/x.hpp": ""}, "scan a\nscan b\nlayers store\nx store\n")
        self.assertEqual(result.returncode, 2)
        self.assertIn("two scanned files are both named x.hpp", result.stderr)

    def test_unknown_layer_fails(self):
        result = self.run_layers({"tv/a.hpp": ""}, self.LAYERS + "a stor\n")
        self.assertEqual(result.returncode, 2)
        self.assertIn("layer 'stor' is not in the layers line", result.stderr)

    def test_exact_module_beats_glob(self):
        files = {"tv/store_a.hpp": '#include "ui_a.hpp"\n', "tv/ui_a.hpp": ""}
        for modules in ("store_* ui\nstore_a store\nui_* ui\n", "store_a store\nstore_* ui\nui_* ui\n"):
            result = self.run_layers(files, self.LAYERS + modules)
            self.assertEqual(result.returncode, 1, modules)
            self.assertIn("(store -> ui)", result.stderr)

    def test_ambiguous_include_fails(self):
        config = "scan a\nscan b b/\ninclude-path a\ninclude-path b\nlayers store ui\nx store\ny store\nb/x ui\n"
        result = self.run_layers({"a/x.hpp": "", "a/y.hpp": '#include "x.hpp"\n', "b/x.hpp": ""}, config)
        self.assertEqual(result.returncode, 2)
        self.assertIn("a/y.hpp:1: 'x.hpp' could be any of a/x.hpp, b/x.hpp", result.stderr)
        config = config.replace("include-path a\n", "")
        result = self.run_layers({"a/x.hpp": "", "a/y.hpp": "#include <x.hpp>\n", "b/x.hpp": ""}, config)
        self.assertEqual(result.returncode, 1)
        self.assertIn("y.hpp -> b/x.hpp not allowed", result.stderr)

    def test_one_module_name_from_two_roots_fails(self):
        config = "scan tv\nscan include\nscan src\nlayers store\n* store\n"
        result = self.run_layers({"tv/iptv_foo.hpp": "", "include/iptv_foo.h": ""}, config)
        self.assertEqual(result.returncode, 2)
        self.assertIn("module 'iptv_foo' is made of files from different roots", result.stderr)
        pair = {"include/iptv_foo.h": "", "src/iptv_foo.cpp": "", "tv/a.hpp": "", "tv/a.cpp": ""}
        self.assertEqual(self.run_layers(pair, config).returncode, 2)
        self.assertEqual(self.run_layers(pair, config + "pair include src\n").returncode, 0)
        del pair["src/iptv_foo.cpp"]
        pair["src/iptv_foo.hpp"] = ""
        result = self.run_layers(pair, config + "pair include src\n")
        self.assertEqual(result.returncode, 2)
        self.assertIn("module 'iptv_foo' is made of files from different roots", result.stderr)

    def test_listed_twice_fails(self):
        files = {"store_a.cpp": '#include "tv/store_b.cpp"\n', "store_b.cpp": '#include "tv/store_a.cpp"\n'}
        result = self.check_layers(files, "cycle-allowed store_a store_b  # one\ncycle-allowed store_b store_a  # two\n")
        self.assertEqual(result.returncode, 2)
        self.assertIn("cycle-allowed store_a store_b is listed twice", result.stderr)
        result = self.check_layers({"store_a.hpp": ""}, "store_a ui\n")
        self.assertEqual(result.returncode, 2)
        self.assertIn("module 'store_a' is listed twice", result.stderr)

    def widget_including(self, target):
        """The repository's own layers.txt over a tree of one widget and its include."""
        config = (ROOT / "opengl-ui/tools/layers.txt").read_text(encoding="utf-8")
        files = {"opengl-ui/src/tv/widgets/row.hpp": f'#include "tv/{target}"\n#include "tv/status_codes.hpp"\n',
                 f"opengl-ui/src/tv/{target}": "", "opengl-ui/src/tv/status_codes.hpp": ""}
        return self.run_layers(files, config)

    def test_widget_includes_model_fails(self):
        result = self.widget_including("model.hpp")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("widgets/row.hpp -> model.hpp not allowed: widgets/row.hpp:1 (widgets -> model)", result.stderr)
        self.assertNotIn("widgets/row.hpp -> status_codes.hpp", result.stderr)

    def test_widget_includes_presenter_fails(self):
        result = self.widget_including("status_text.hpp")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("widgets/row.hpp -> status_text.hpp not allowed: widgets/row.hpp:1 (widgets -> presenter)",
                      result.stderr)
        self.assertNotIn("widgets/row.hpp -> status_codes.hpp", result.stderr)

    def test_colour_outside_tokens_fails(self):
        config = (ROOT / "opengl-ui/tools/layers.txt").read_text(encoding="utf-8")
        files = {"opengl-ui/src/tv/widgets/row.cpp": "auto c = Color::rgb(0x190807);\n",
                 "opengl-ui/src/tv/home_screen.cpp": "// Color::rgb(1) in a comment\nauto c = Color::rgb (2);\n",
                 "opengl-ui/src/tv/widgets/tokens.cpp": "Color hex(unsigned v) { return Color::rgb(v); }\n"}
        result = self.run_layers(files, config)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("widgets/row.cpp -> Color::rgb( not allowed: widgets/row.cpp:1 ('Color::rgb(' in widgets)",
                      result.stderr)
        self.assertIn("home_screen.cpp -> Color::rgb( not allowed: home_screen.cpp:2 ('Color::rgb(' in ui)",
                      result.stderr)
        self.assertNotIn("widgets/tokens.cpp -> Color::rgb(", result.stderr)

    def test_text_request_includes_model_fails(self):
        config = (ROOT / "opengl-ui/tools/layers.txt").read_text(encoding="utf-8")
        files = {"opengl-ui/src/tv/text_request.hpp": '#include "tv/model.hpp"\n',
                 "opengl-ui/src/tv/model.hpp": "", "opengl-ui/src/tv/text_input.hpp": '#include "tv/model.hpp"\n'}
        result = self.run_layers(files, config)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("text_request.hpp -> model.hpp not allowed: text_request.hpp:1 (domain -> model)", result.stderr)
        self.assertNotIn("text_input.hpp -> model.hpp", result.stderr)

    # 3g1 moved the simple prompts to TextInput (ui), 3g2 the forms: none is left.
    IME_IN_MODEL = {}

    def test_no_ime_calls_in_model_after_part1(self):
        for path in sorted((ROOT / "opengl-ui/src/tv").glob("model*.[ch]pp")):
            count = path.read_text(encoding="utf-8").count("iptv_ime_")
            self.assertLessEqual(count, self.IME_IN_MODEL.get(path.name, 0), path.name)

    # The project's own rule: the keyboard is the interface's, never Model's.
    def test_ime_in_model_fails(self):
        config = (ROOT / "opengl-ui/tools/layers.txt").read_text(encoding="utf-8")
        files = {"opengl-ui/src/tv/model_remote.cpp": "void f() { iptv_ime_cancel(); }\n",
                 "opengl-ui/src/tv/form_flow.cpp": "bool b = iptv_ime_busy();\n",
                 "opengl-ui/src/tv/status_text.cpp": "// iptv_ime_poll() in a comment\nvoid g() { iptv_ime_poll(); }\n",
                 "opengl-ui/src/tv/text_input.cpp": "void h() { iptv_ime_init(); }\n"}
        result = self.run_layers(files, config)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("model_remote.cpp -> iptv_ime_ not allowed: model_remote.cpp:1 ('iptv_ime_' in model)",
                      result.stderr)
        self.assertIn("form_flow.cpp -> iptv_ime_ not allowed: form_flow.cpp:1 ('iptv_ime_' in model)", result.stderr)
        self.assertIn("status_text.cpp -> iptv_ime_ not allowed: status_text.cpp:2 ('iptv_ime_' in presenter)",
                      result.stderr)
        self.assertNotIn("text_input.cpp", result.stderr)

    def test_repository_layers_pass(self):
        result = subprocess.run([sys.executable, str(ROOT / "opengl-ui/tools/check-layers.py")],
                                capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_direct_stop_during_drain_does_not_reopen(self):
        # Execute the production EOF/reconnect branch with a deterministic drain
        # that receives Stop, without requiring the console networking backend.
        player = (ROOT / "src/iptv_player.cpp").read_text()
        direct = player.split("int RunDirect(", 1)[1].split("\n} // namespace", 1)[0]
        completion = direct[direct.index("        bool finished_ok = true;"):]
        harness = r'''
#include <cassert>
constexpr int IPTV_STREAM_OK = 0;
enum class FeedResult { ok, failed };
enum class DirectEnd { finish_error };
struct { DirectEnd end; unsigned reconnects = 0; } gDirectDiagnostics;
char gLastPlaybackError[1]{};
void SetLastPlaybackError(const char *) {}
void sceKernelUsleep(unsigned) {}
struct Runner {
    bool stop_on_drain, stopped = false, presented = true;
    unsigned starts = 0;
    int Finish() { stopped = stop_on_drain; return 0; }
    bool StopRequested() { return stopped; }
    bool HasPresentedVideo() { return presented; }
    bool Start() { ++starts; presented = false; return false; }
};
bool ShouldReconnectLive(bool live, bool presented, FeedResult) { return live && presented; }
bool WaitForRefresh(Runner *, unsigned) { return true; }
bool reconnecting = false;
int complete(Runner *runner, bool reconnect_live) {
    unsigned attempt = 0;
    auto fed = FeedResult::ok;
    while (attempt < 3u) {
''' + completion + r'''
int main() {
    Runner stopped{true};
    assert(complete(&stopped, true) == 1);
    assert(stopped.starts == 0 && stopped.presented);
    Runner finite{false};
    assert(complete(&finite, false) == 0 && finite.starts == 0);
    Runner live{false};
    assert(complete(&live, true) == -1 && live.starts == 1);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "direct-stop.cpp"
            source.write_text(harness)
            executable = str(Path(directory) / "direct-stop")
            subprocess.run(["clang++", "-std=c++20", "-Wall", "-Werror", str(source), "-o", executable], check=True)
            subprocess.run([executable], check=True, timeout=5)

    def test_audio_fallback_downmix_and_reset(self):
        flags = shlex.split(subprocess.check_output(
            ["pkg-config", "--cflags", "--libs", "libavcodec", "libswresample", "libavutil"], text=True))
        with tempfile.TemporaryDirectory() as directory:
            executable = str(Path(directory) / "audio")
            subprocess.run(["clang", "-std=c11", "-O1", "-fsanitize=address,undefined", "-Iinclude",
                "src/iptv_audio_decode.c", "tests/test_audio_decode.c", *flags, "-lm", "-o", executable], cwd=ROOT, check=True)
            # The surround fixtures' tone must come out at the source's level: 22000 is out of
            # reach of a mix scaled down so that it cannot clip (it peaked near 9650).
            for kind, fixture, least_peak in ((15, "aac-stereo.aac", 0), (15, "aac-surround.bin", 22000),
                                              (129, "ac3-surround.bin", 22000), (135, "eac3-surround.bin", 22000),
                                              (130, "dts-surround.bin", 22000), (17, "aac-latm.bin", 0)):
                with self.subTest(fixture=fixture):
                    subprocess.run([executable, str(kind), str(ROOT / "tests/fixtures" / fixture), str(least_peak)],
                                   check=True, timeout=10)

    def test_audio_surround_speaker_mapping_and_stereo_no_upmix(self):
        flags = shlex.split(subprocess.check_output(
            ["pkg-config", "--cflags", "--libs", "libavcodec", "libswresample", "libavutil"], text=True))
        with tempfile.TemporaryDirectory() as directory:
            executable = str(Path(directory) / "audio")
            subprocess.run(["clang", "-std=c11", "-O1", "-fsanitize=address,undefined", "-Iinclude",
                "src/iptv_audio_decode.c", "tests/test_audio_decode.c", *flags, "-lm", "-o", executable], cwd=ROOT, check=True)
            for codec, kind, layout, channels in (("aac", 15, "5.1", 6), ("aac", 15, "5.1(side)", 6),
                                                  ("aac", 15, "7.1", 8), ("ac3", 129, "5.1(side)", 6),
                                                  ("eac3", 135, "5.1(side)", 6), ("dca", 130, "5.1(side)", 6)):
                for speaker in range(channels):
                    fixture = str(Path(directory) / "speaker.aac")
                    tones = ["0"] * channels
                    tones[speaker] = "0.5*sin(2*PI*%d*t)" % (60 if speaker == 3 else 997)
                    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i",
                        "aevalsrc=" + "|".join(tones) + ":s=48000:d=0.2:c=" + layout,
                        "-c:a", codec, "-strict", "-2", "-b:a", "768k" if codec == "dca" else "512k",
                        "-f", {"aac": "adts", "dca": "dts"}.get(codec, codec), fixture], check=True)
                    mapped = speaker if speaker < 6 else speaker - 2
                    with self.subTest(codec=codec, layout=layout, speaker=speaker):
                        subprocess.run([executable, str(kind), fixture, "1000", "6", str(1 << mapped)], check=True, timeout=10)
            subprocess.run([executable, "15", str(ROOT / "tests/fixtures/aac-stereo.aac"), "0", "6", "3"], check=True, timeout=10)

    def test_mp2_decodes_mpeg1_stereo_and_mpeg2_mono(self):
        with tempfile.TemporaryDirectory() as directory:
            executable = str(Path(directory) / "mp2")
            subprocess.run(["clang", "-std=c11", "-O1", "-fsanitize=address,undefined",
                            "-Iinclude", "tests/test_mp2_decode.c", "-lm", "-o", executable],
                           cwd=ROOT, check=True)
            subprocess.run([executable, str(ROOT / "tests/fixtures/mp2-stereo-48k.mp2"),
                            str(ROOT / "tests/fixtures/mp2-mono-24k.mp2")], check=True, timeout=10)

    def test_startup_probe_is_diagnostic_only_and_flushes_each_stage(self):
        source = (ROOT / "src/main.cpp").read_text()
        helper = source.split("void StartupProbe(", 1)[1].split("struct NotificationRequest", 1)[0]
        self.assertIn("#if IPTV_PROBE", helper)
        self.assertIn('reset ? "w" : "a"', helper)
        self.assertIn("std::fclose(file)", helper)
        self.assertIn('StartupProbe("main-entered", true);', source)
        self.assertIn('StartupProbe("catalog-ready");', source)
        with tempfile.TemporaryDirectory() as directory:
            first, second = Path(directory) / "first.txt", Path(directory) / "second.txt"
            helper = helper.replace("/data/ProsperoTV-startup-probe.txt", str(first))
            helper = helper.replace("/download0/iptv-startup-probe.txt", str(second))
            unit = Path(directory) / "startup.cpp"
            unit.write_text('#include <cstdio>\n#include <initializer_list>\n#define IPTV_PROBE 1\nvoid StartupProbe('
                            + helper + '\nint main() { StartupProbe("old", true); StartupProbe("main-entered", true); StartupProbe("catalog-ready"); }\n')
            executable = str(Path(directory) / "startup")
            subprocess.run(["clang++", "-std=c++20", str(unit), "-o", executable], check=True)
            subprocess.run([executable], check=True, timeout=5)
            for path in (first, second):
                self.assertEqual(path.read_text(), "curl-startup-v1 main-entered\ncurl-startup-v1 catalog-ready\n")

    def test_curl_probe_string_allocation_uses_app_heap(self):
        player = (ROOT / "src/iptv_player.cpp").read_text()
        helper = player.split("char *CurlProbeDuplicate", 1)[1].split("void RunCurlDownloadProbe", 1)[0]
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "duplicate.cpp"
            source.write_text('#include <cstdlib>\n#include <cstring>\n#include <cassert>\nchar *CurlProbeDuplicate' + helper + '''
int main() {
    const char *values[] = {"", "test string"};
    for (const char *value : values) {
        char *copy = CurlProbeDuplicate(value);
        assert(copy && copy != value && std::strcmp(copy, value) == 0);
        std::free(copy);
    }
}
''')
            executable = str(Path(directory) / "duplicate")
            subprocess.run(["clang++", "-std=c++20", str(source), "-o", executable], check=True)
            subprocess.run([executable], check=True, timeout=5)
        normalized = " ".join(player.split())
        self.assertIn("curl_global_init_mem(CURL_GLOBAL_DEFAULT, std::malloc", normalized)
        self.assertIn("std::free, std::realloc, CurlProbeDuplicate, std::calloc", normalized)

    def test_curl_probe_compatibility(self):
        player = (ROOT / "src/iptv_player.cpp").read_text()
        shim = player[player.index('extern "C" int getpwuid_r'):player.index("#endif")]
        for name in ("getpwuid_r", "recvmmsg", "sendmmsg", "if_nametoindex", "gmtime_r", "dladdr", "_setjmp", "_longjmp"):
            shim = shim.replace(name + "(", "probe_" + name + "(")
        if platform.machine().lower() in {"aarch64", "arm64"}:
            # Execute the same tail-call forwarding on the host ISA. A C wrapper
            # would save its own invalid stack frame instead of the caller's.
            shim = shim.replace('"jmp setjmp"', '"b setjmp"')
            shim = shim.replace('"jmp longjmp"', '"b longjmp"')
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "probe.cpp"
            source.write_text("#include <pwd.h>\n#include <errno.h>\n#include <fcntl.h>\n#include <unistd.h>\n#include <sys/socket.h>\n#include <cassert>\n#include <atomic>\n#include <time.h>\n#include <dlfcn.h>\n#include <setjmp.h>\n"
                + shim + '''
int main() {
    assert(probe_recvmmsg(-1, nullptr, 0, 0, nullptr) == -1 && errno == ENOSYS);
    assert(probe_sendmmsg(-1, nullptr, 0, 0) == -1 && errno == ENOSYS);
    assert(probe_if_nametoindex("unsupported") == 0 && errno == ENXIO);
    time_t epoch = 0;
    struct tm converted{};
    assert(probe_gmtime_r(&epoch, &converted) == &converted);
    assert(converted.tm_year == 70 && converted.tm_mon == 0 && converted.tm_mday == 1);
    assert(probe_gmtime_r(nullptr, &converted) == nullptr && errno == EINVAL);
    Dl_info info{};
    assert(probe_dladdr(&epoch, &info) == 0 && info.dli_fname == nullptr);
    jmp_buf context;
    const int resumed = probe__setjmp(context);
    if (resumed == 0)
        probe__longjmp(context, 7);
    assert(resumed == 7);
}
''')
            executable = str(Path(directory) / "probe")
            subprocess.run(["clang++", "-std=c++20", str(source), "-o", executable], check=True)
            subprocess.run([executable], check=True, timeout=5)

    def test_alternative_download_probe_is_bounded_and_keeps_tls_verification(self):
        player = (ROOT / "src/iptv_player.cpp").read_text()
        probe = player.split("void RunCurlDownloadProbe(", 1)[1].split("enum class FeedResult", 1)[0]
        self.assertIn('CURLOPT_PROTOCOLS_STR, "http,https"', probe)
        self.assertIn('CURLOPT_REDIR_PROTOCOLS_STR, "http,https"', probe)
        self.assertIn("CURLOPT_TIMEOUT_MS, 10000L", probe)
        self.assertIn("CURLOPT_MAXREDIRS, 5L", probe)
        self.assertIn("16u * 1024u * 1024u", probe)
        self.assertNotIn("CURLOPT_SSL_VERIFYPEER", probe)
        self.assertNotIn("CURLOPT_VERBOSE", probe)
        self.assertIn("curl_easy_cleanup(curl)", probe)
        self.assertIn("StopRequested()", probe)
        build = (ROOT / "tools/build-probe-curl.sh").read_text()
        self.assertIn("-DCURL_DISABLE_SOCKETPAIR=ON", build)
        self.assertIn("-DENABLE_THREADED_RESOLVER=ON", build)
        self.assertIn("nm -u", build)
        self.assertNotIn('extern "C" int pipe2', player)

    def test_download_probe_retains_prefix_and_is_bounded(self):
        player = (ROOT / "src/iptv_player.cpp").read_text()
        probe = player.split("        if (!download_probe_done)", 1)[1].split("        else\n#endif", 1)[0]
        self.assertIn("probe_capacity = 16u * 1024u * 1024u", probe)
        self.assertIn("MonotonicUsec() - started < UINT64_C(10000000)", probe)
        self.assertIn("!runner->StopRequested()", probe)
        self.assertIn("std::memcpy(prefix, read_buffer", probe)
        loop = probe.split("while (used < probe_capacity", 1)[1].split("gDirectDiagnostics.download_probe_us", 1)[0]
        self.assertNotIn("runner->Push", loop)
        self.assertNotIn("OpenStream", probe)
        self.assertIn("runner->Push(prefix, used)", probe)
        self.assertIn("delete[] prefix", probe)

    def test_network_batches_do_not_expand_demux_chunks(self):
        player = (ROOT / "src/iptv_player.cpp").read_text()
        self.assertIn("kNetworkReadBytes = 256u * 1024u", player)
        self.assertIn("std::uint8_t[kNetworkReadBytes]", player)
        self.assertNotIn("ReadStream(request, read_buffer, kReadBytes)", player)
        loop = player.split("    void ReadAheadLoop()", 1)[1].split("    int StopReadAhead", 1)[0]
        self.assertIn("chunk = kReadBytes", loop)
        self.assertNotIn("kNetworkReadBytes", loop)

    def test_native_buffering_and_timestamp_state(self):
        with tempfile.TemporaryDirectory() as directory:
            executable = str(Path(directory) / "native-state")
            subprocess.run(["clang", "-std=gnu11", "-O1", "-g", "-fsanitize=address,undefined",
                            "-fno-omit-frame-pointer", "-ffunction-sections",
                            "-fdata-sections", "-DIPTV_NATIVE_BACKEND_STATE_TEST",
                            "-Iinclude", "-Isrc", "src/iptv_native_backend.c",
                            "src/iptv_audio_normalize.c", "-lm",
                            "-Xlinker", "--gc-sections", "-o", executable], cwd=ROOT, check=True)
            subprocess.run([executable], check=True, timeout=10)

    def test_native_overlay_chroma_and_hdr_white(self):
        with tempfile.TemporaryDirectory() as directory:
            obj = str(Path(directory) / "overlay.o")
            executable = str(Path(directory) / "overlay")
            flags = ["-O1", "-g", "-ffunction-sections", "-fdata-sections",
                     "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-Iinclude", "-Isrc"]
            subprocess.run(["clang", "-std=gnu11", *flags, "-DIPTV_NATIVE_OVERLAY_TEST",
                            "-c", "src/iptv_native_agc_present.c", "-o", obj], cwd=ROOT, check=True)
            subprocess.run(["clang++", "-std=c++20", *flags, obj, "src/iptv_color.cpp",
                            "-Wl,--gc-sections", "-o", executable], cwd=ROOT, check=True)
            subprocess.run([executable], check=True, timeout=10)

    def test_http_receive_block_is_configured_on_template(self):
        http = (ROOT / "src/iptv_http.cpp").read_text()
        init = http.split("Status InitContext()\n", 1)[1].split("void TermContext()\n", 1)[0]
        self.assertIn("sceHttpSetRecvBlockSize(g_http_template, 64u * 1024u) < 0", init)

    def test_direct_probe_separates_network_and_queue_waits(self):
        player = (ROOT / "src/iptv_player.cpp").read_text()
        feed = player.split("FeedResult FeedRequest(", 1)[1].split("int SubmitWebmVideo", 1)[0]
        for operation, field in (("ReadStream(request", "read"), ("runner->Push(buffer", "push")):
            self.assertLess(feed.index(field + "_started = MonotonicUsec()"), feed.index(operation))
            self.assertLess(feed.index(operation), feed.index("diagnostics->" + field + "_total_us += elapsed"))
            self.assertIn("direct_" + field + "_total_us=%llu", player)
            self.assertIn("direct_" + field + "_max_us=%llu", player)

    def test_inline_media_seek_falls_back_and_never_waits_forever(self):
        player = (ROOT / "src/iptv_player.cpp").read_text()
        runner = player.split("class StreamRunner", 1)[1]
        commit = runner.split("    bool CommitMediaSeek(", 1)[1].split("    void FailMediaSeek(", 1)[0]
        wait = commit.split("while (", 1)[1].split("sceKernelUsleep", 1)[0]
        for condition in ("StopRequested()", "read_ahead_done_", "deadline"):
            self.assertIn(condition, wait)
        self.assertNotIn("iptv_stream_", commit)
        loop = runner.split("    void ReadAheadLoop()", 1)[1].split("    int StopReadAhead", 1)[0]
        self.assertLess(loop.index("RestartMediaTimeline()"), loop.index("iptv_stream_push"))
        restart = runner.split("    void RestartMediaTimeline()", 1)[1].split("    void ReportSeek()", 1)[0]
        self.assertLess(restart.index("read_ahead_read_.store"), restart.index("iptv_stream_discontinuity"))
        self.assertLess(restart.index("iptv_stream_discontinuity"), restart.index("seek_hint"))
        arm = runner.split("    void ArmMediaSeek(bool armed)", 1)[1].split("    std::int64_t TakeMediaSeek()", 1)[0]
        for condition in ("!live_", "!history_", "RunnerMode::transport_stream", "kInlineMediaSeek"):
            self.assertIn(condition, arm)
        stop = runner.split("    bool StopRequested()", 1)[1].split("    const iptv_stream_telemetry_t", 1)[0]
        self.assertIn("gMediaSeekRequest.load(std::memory_order_acquire) >= 0 && !TakesSeekInline()", stop)
        speed = player.split("int iptv_player_set_speed(", 1)[1].split("int iptv_player_pause_media(", 1)[0]
        self.assertLess(speed.index("gMediaSeekReopen.store(true"), speed.index("iptv_player_seek_media("))
        fail = runner.split("    void FailMediaSeek(", 1)[1].split("    bool SeekAwaitingPicture()", 1)[0]
        self.assertLess(fail.index("PlaybackStopRequested()"), fail.index("gMediaSeekReopen.store(true"))
        container = player.split("int RunContainer(const char *url, StreamRunner *runner, "
                                 "const iptv::http::RequestHeaders *headers,\n                 "
                                 "const std::string *manifest)\n{", 1)[1]
        self.assertIn("runner->SeekAwaitingPicture() && !runner->PlaybackStopRequested()", container)
        waits = player.split("struct NetworkWaitsFollowControls", 1)[1].split("};", 1)[0]
        self.assertIn("NetworkWaitEnds()", waits)
        waiting = runner.split("    bool SeekWaiting() const", 1)[1].split("    bool NetworkWaitEnds()", 1)[0]
        self.assertIn("!media_seek_pending_", waiting)
        self.assertIn("TakesSeekInline()", waiting)
        replay = player.split("static int RunPlayer(", 1)[1]
        self.assertLess(replay.index("gMediaSeekRequest.exchange(-1"), replay.index("gMediaSeekReopen.store(false"))

    def test_input_ring_empty_does_not_restart_startup_buffering(self):
        player = (ROOT / "src/iptv_player.cpp").read_text()
        loop = player.split("    void ReadAheadLoop()", 1)[1].split("    int StopReadAhead", 1)[0]
        # Buffering belongs to timestamped media queues, never the raw input ring.
        self.assertNotIn("primed", loop)
        self.assertNotIn("ReadAheadPrime", loop)

    def test_probe_preserves_attempt_before_cleanup(self):
        player = (ROOT / "src/iptv_player.cpp").read_text()
        close = player.split("    int Close(", 1)[1].split("    std::uint64_t PlayerCleanupCount", 1)[0]
        self.assertLess(close.index("StopReadAhead("), close.index("SaveReceipt("))
        self.assertLess(close.index("SaveReceipt("), close.index("iptv_stream_cleanup("))
        self.assertIn("video_codec != IPTV_STREAM_VIDEO_UNKNOWN", close)
        self.assertIn('std::remove("/download0/iptv-attempt-receipt.txt")', player)
        self.assertIn("std::rename(temporary, receipt_path)", player)

    def run_init(self, param, **values):
        environment = os.environ.copy()
        environment.update(values)
        return subprocess.run(
            ["bash", str(ROOT / "tools/init-project.sh"), str(param)],
            cwd=ROOT,
            env=environment,
            check=False,
            capture_output=True,
            text=True,
        )

    def test_init_coordinates_media_identity(self):
        with tempfile.TemporaryDirectory() as directory:
            param = Path(directory) / "param.json"
            param.write_text(
                json.dumps(
                    {
                        "contentId": "UP9000-PPSA99999_00-HELLOWORLD000001",
                        "localizedParameters": {
                            "defaultLanguage": "en-US",
                            "en-US": {"titleName": "Old"},
                        },
                        "gameIntent": {"permittedIntents": [{"intentType": "launchActivity"}]},
                    }
                ),
                encoding="utf-8",
            )
            result = self.run_init(
                param,
                TITLE_ID="PPSA12345",
                APP_NAME="Moon Client",
                APP_CATEGORY="media",
                CONTENT_SUFFIX="MOONCLIENT000001",
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            configured = json.loads(param.read_text(encoding="utf-8"))
            self.assertEqual(configured["titleId"], "PPSA12345")
            self.assertEqual(configured["conceptId"], "12345")
            self.assertEqual(configured["contentId"], "UP9000-PPSA12345_00-MOONCLIENT000001")
            self.assertEqual(configured["localizedParameters"]["en-US"]["titleName"], "Moon Client")
            self.assertEqual(configured["applicationCategoryType"], 65536)
            self.assertEqual(configured["contentBadgeType"], 2)
            self.assertNotIn("gameIntent", configured)

    def test_init_rejects_invalid_title_without_rewriting(self):
        with tempfile.TemporaryDirectory() as directory:
            param = Path(directory) / "param.json"
            original = '{"contentId":"UP9000-PPSA99999_00-HELLOWORLD000001"}\n'
            param.write_text(original, encoding="utf-8")
            result = self.run_init(param, TITLE_ID="PPSA12", APP_NAME="Broken")
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(param.read_text(encoding="utf-8"), original)

    def test_init_derives_game_suffix_and_preserves_mode(self):
        with tempfile.TemporaryDirectory() as directory:
            param = Path(directory) / "param.json"
            param.write_text(
                json.dumps(
                    {
                        "contentId": "UP9000-PPSA99999_00-HELLOWORLD000001",
                        "localizedParameters": {
                            "defaultLanguage": "en-US",
                            "en-US": {"titleName": "Old"},
                        },
                    }
                ),
                encoding="utf-8",
            )
            param.chmod(0o640)
            result = self.run_init(
                param, TITLE_ID="PPSA54321", APP_NAME="Native Sample", CONTENT_SUFFIX=""
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            configured = json.loads(param.read_text(encoding="utf-8"))
            self.assertEqual(configured["contentId"], "UP9000-PPSA54321_00-NATIVESAMPLE0000")
            self.assertEqual(configured["applicationCategoryType"], 0)
            self.assertEqual(configured["contentBadgeType"], 1)
            self.assertEqual(
                configured["gameIntent"]["permittedIntents"],
                [{"intentType": "launchActivity"}],
            )
            self.assertEqual(param.stat().st_mode & 0o777, 0o640)

    def test_undeploy_dry_run_resolves_only_current_title(self):
        environment = os.environ.copy()
        environment.update(PS5_HOST="192.0.2.1", DEPLOY_DRY_RUN="1")
        result = subprocess.run(
            ["bash", str(ROOT / "tools/deploy.sh"), "undeploy"],
            cwd=ROOT,
            env=environment,
            check=False,
            capture_output=True,
            text=True,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(f"/data/homebrew/{TITLE_ID}/", result.stdout)
        # An image left by an older version is still cleaned up.
        self.assertIn(f"{TITLE_ID}.{{ffpkg,ffpfsc}}", result.stdout)
        self.assertIn("no network request was sent", result.stdout)

    def test_deploy_dry_run_uses_mocked_build_and_no_network(self):
        with tempfile.TemporaryDirectory() as directory:
            sandbox = Path(directory)
            (sandbox / "tools").mkdir()
            (sandbox / "sce_sys").mkdir()
            shutil.copy2(ROOT / "tools/deploy.sh", sandbox / "tools/deploy.sh")
            (sandbox / "sce_sys/param.json").write_text(
                '{"titleId":"PPSA12345"}\n', encoding="utf-8"
            )

            mock_bin = sandbox / "mock-bin"
            mock_bin.mkdir()
            mock_make = mock_bin / "make"
            mock_make.write_text(
                "#!/usr/bin/env bash\n"
                "printf '%s\\n' \"$*\" > \"$MOCK_ROOT/make-arguments\"\n"
                "mkdir -p \"$MOCK_ROOT/dist/PPSA12345/sce_sys\"\n"
                "printf eboot > \"$MOCK_ROOT/dist/PPSA12345/eboot.bin\"\n"
                "printf param > \"$MOCK_ROOT/dist/PPSA12345/sce_sys/param.json\"\n",
                encoding="utf-8",
            )
            mock_make.chmod(0o755)

            environment = os.environ.copy()
            environment.update(
                PS5_HOST="192.0.2.1",
                DEPLOY_DRY_RUN="1",
                MOCK_ROOT=str(sandbox),
                PATH=f"{mock_bin}{os.pathsep}{environment['PATH']}",
            )
            result = subprocess.run(
                ["bash", str(sandbox / "tools/deploy.sh")],
                cwd=sandbox,
                env=environment,
                check=False,
                capture_output=True,
                text=True,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("/data/homebrew/PPSA12345/\n", result.stdout)
            self.assertIn("Would publish 2 files", result.stdout)
            self.assertIn("no network request was sent", result.stdout)
            built = sandbox / "make-arguments"
            self.assertEqual(built.read_text(encoding="utf-8").split()[-1], "app")

            # The folder is the only output: an image format is refused before any build.
            built.unlink()
            environment["DEPLOY_FORMAT"] = "ffpkg"
            refused = subprocess.run(
                ["bash", str(sandbox / "tools/deploy.sh")],
                cwd=sandbox,
                env=environment,
                check=False,
                capture_output=True,
                text=True,
            )
            self.assertEqual(refused.returncode, 2, refused.stdout)
            self.assertIn("DEPLOY_FORMAT", refused.stderr)
            self.assertFalse(built.exists())

    def test_boilerplate_runtime_and_title_layout_are_preserved(self):
        manifest = (ROOT / "runtime/libc.prx.sha256").read_text(encoding="utf-8").split()
        self.assertEqual(len(manifest), 2)
        self.assertEqual(manifest[1], "*libc.prx")

        build = (ROOT / "tools/build.sh").read_text(encoding="utf-8")
        for required in (
            'mkdir -p "$app/sce_sys" "$app/sce_module"',
            'self --sign --in "$build/eboot.elf" --out "$app/eboot.bin"',
            '(cd "$root/runtime" && sha256sum --check --strict libc.prx.sha256)',
            'runtime_modules=("$root/runtime/libc.prx")',
            'cp "$input" "$app/sce_module/$name"',
            'self --inspect --file "$app/eboot.bin"',
        ):
            self.assertIn(required, build)

    def test_automation_builds_the_zip_only(self):
        workflow = (ROOT / ".github/workflows/tooling.yml").read_text(encoding="utf-8")
        self.assertNotIn("ffpfsc", workflow.lower())
        self.assertNotIn("ffpkg", workflow.lower())
        self.assertIn("run: make app", workflow)
        self.assertIn('sha256sum "$TITLE_ID.zip" > SHA256SUMS', workflow)
        self.assertIn('assets=("release/$TITLE_ID.zip" "release/SHA256SUMS")', workflow)
        # The ZIP is attested (signed provenance) once final, before the upload.
        attest = (
            "uses: actions/attest@1e69f48acb82d1966a394da916b4c1698aa569d6"
            " # v4.2.2"
        )
        self.assertEqual(workflow.count(attest), 1)
        checked = workflow.index("(cd dist-app && sha256sum")
        upload = workflow.index("- name: Upload the app\n")
        self.assertLess(checked, workflow.index(attest))
        self.assertLess(workflow.index(attest), upload)
        self.assertIn("subject-path: dist-app/${{ env.TITLE_ID }}.zip\n", workflow)
        self.assertIn(
            "if: github.event_name != 'pull_request' && !github.event.repository.private\n",
            workflow,
        )
        needed = ("contents: read", "id-token: write", "attestations: write")
        for permission in needed:
            self.assertIn(f"      {permission}\n", workflow)
        # No image is built: no target, no build mode, no script branch, no tooling.
        gone = ("ffpkg", "ffpfsc", "exfat", "ufs2tool", "mkpfs")
        for name in ("Makefile", "tools/build.sh", "build.ps1",
                     ".github/workflows/tooling.yml"):
            text = (ROOT / name).read_text(encoding="utf-8").lower()
            for word in gone:
                self.assertNotIn(word, text, name)
        makefile = (ROOT / "Makefile").read_text(encoding="utf-8")
        self.assertNotIn("\npackages:", makefile)
        self.assertNotIn("DEPLOY_FORMAT", makefile)
        self.assertNotIn("OutputFormat", (ROOT / "build.ps1").read_text(encoding="utf-8"))
        for name in ("setup-packaging-dependencies.sh", "setup-ffpkg-tooling.ps1",
                     "setup-mkpfs-tooling.ps1", "pack-exfat.py"):
            self.assertFalse((ROOT / "tools" / name).exists(), name)
        # A deploy builds and uploads the folder; it only deletes an old image.
        deploy = (ROOT / "tools/deploy.sh").read_text(encoding="utf-8")
        self.assertIn('make -C "$root" --no-print-directory app\n', deploy)
        self.assertNotIn("$format", deploy)

    def test_shared_ci_caches_have_one_key_and_one_writer(self):
        # A job finds another's entry only under the same path and key; one job saves it.
        workflow = (ROOT / ".github/workflows/tooling.yml").read_text(encoding="utf-8")
        for name in ("ffmpeg-host", "baked-fonts"):
            steps = [step for step in workflow.split("      - name: ") if f"key: {name}-" in step]
            self.assertEqual(len(steps), 2, name)
            places = [re.findall(r"^ +(?:path|key): .*$", step, re.M) for step in steps]
            self.assertEqual(places[0], places[1], name)
            self.assertEqual(sum("uses: actions/cache@" in step for step in steps), 1, name)
            self.assertEqual(sum("uses: actions/cache/restore@" in step for step in steps), 1, name)
        # A release bakes its own fonts.
        app = workflow.split("\n  app:\n")[1].split("\n  player:\n")[0]
        self.assertIn("Restore the baked fonts\n        if: github.ref_type != 'tag'\n", app)

    def test_zlib_comes_from_a_second_address_when_the_first_is_wrong(self):
        # Stand-ins for wget and zlib itself; the script is the real one with their checksum.
        source = (ROOT / "tools/setup-native-dependencies.sh").read_text(encoding="utf-8")
        for good, status in (("github.com", 0), ("zlib.net", 0), ("nowhere", 1)):
            with self.subTest(good=good), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                zlib = root / "zlib-1.3.2"
                zlib.mkdir()
                (zlib / "configure").write_text("#!/bin/sh\n", encoding="utf-8")
                (zlib / "configure").chmod(0o755)
                (zlib / "Makefile").write_text(
                    "all:\ninstall:\n\tmkdir -p $(DESTDIR)/usr/include $(DESTDIR)/usr/lib\n"
                    "\ttouch $(DESTDIR)/usr/include/zlib.h $(DESTDIR)/usr/lib/libz.a\n",
                    encoding="utf-8")
                subprocess.run(["tar", "-czf", "good.tar.gz", "zlib-1.3.2"], cwd=root, check=True)
                digest = hashlib.sha256((root / "good.tar.gz").read_bytes()).hexdigest()
                (root / "tools").mkdir()
                (root / "bin").mkdir()
                script, count = re.subn(r'zlib_hash="[0-9a-f]{64}"', f'zlib_hash="{digest}"', source)
                self.assertEqual(count, 1)
                (root / "tools/setup.sh").write_text(script, encoding="utf-8")
                wget = root / "bin/wget"
                wget.write_text(
                    "#!/usr/bin/env bash\nout=${@: -1}\n"
                    f'if [[ $* == *{good}* ]]; then cp "{root}/good.tar.gz" "$out"\n'
                    'else echo "<html>busy</html>" > "$out"; fi\n', encoding="utf-8")
                wget.chmod(0o755)
                done = subprocess.run(
                    ["bash", "tools/setup.sh", "--skip-sdk"], cwd=root, text=True,
                    env={**os.environ, "PATH": f"{root / 'bin'}:{os.environ['PATH']}"},
                    capture_output=True, check=False)
                self.assertEqual(done.returncode, status, done.stderr)
                made = root / ".deps/native/zlib/root/usr/lib/libz.a"
                self.assertEqual(made.is_file(), status == 0)
                self.assertEqual("<html>busy</html>" in done.stderr, good != "github.com", done.stderr)

    def test_release_job_never_replaces_published_files(self):
        workflow = (ROOT / ".github/workflows/tooling.yml").read_text(encoding="utf-8")
        self.assertNotIn("--clobber", workflow)
        self.assertNotIn("delete-asset", workflow)
        self.assertNotIn("gh release edit", workflow)
        # One upload, to a release that has no ZIP yet; one warning otherwise.
        self.assertEqual(workflow.count("gh release upload"), 1)
        self.assertIn("--json assets --jq '.assets[].name'", workflow)
        self.assertIn("::warning title=Release files not from this run::", workflow)
        self.assertIn("--verify-tag", workflow)

    def test_pull_request_builds_are_named_and_labelled(self):
        workflow = (ROOT / ".github/workflows/tooling.yml").read_text(encoding="utf-8")
        self.assertIn(
            'echo "artifact=${GITHUB_REPOSITORY##*/}-PR$PR_NUMBER-$short" >> "$GITHUB_OUTPUT"',
            workflow,
        )
        self.assertIn('echo "BUILD_LABEL=PR $PR_NUMBER, $short" >> "$GITHUB_ENV"', workflow)
        self.assertIn("PR_HEAD: ${{ github.event.pull_request.head.sha }}", workflow)
        self.assertIn("name: ${{ steps.label.outputs.artifact }}", workflow)
        # Every other build keeps the name it had.
        self.assertIn('echo "artifact=prospero-tv-$GITHUB_SHA-release" >> "$GITHUB_OUTPUT"', workflow)
        # A contributor's code is never built with write access or secrets.
        self.assertNotIn("pull_request_target:", workflow)

        build = (ROOT / "tools/build.sh").read_text(encoding="utf-8")
        self.assertIn('> "$app/build-label.txt"', build)
        self.assertLess(build.index("BUILD_LABEL must be"), build.index("setup-native-dependencies.sh"))
        start = build.index("if [[ -n ${BUILD_LABEL:-} ]]; then")
        check = build[start : build.index("\nfi\n", start) + 4]
        for label, accepted in (
            ("PR 12, 1a2b3c4", True),
            ("pacing_test #2 v1.0-b", True),
            ("x" * 40, True),
            ("x" * 41, False),
            ("PR 12; rm -rf", False),
            ("two\nlines", False),
            ("$(id)", False),
            ("a/b", False),
        ):
            result = subprocess.run(
                ["bash", "-c", check],
                env={**os.environ, "BUILD_LABEL": label},
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(result.returncode == 0, accepted, label)
        # The version shown and compared is param.json's alone.
        self.assertNotIn("contentVersion", workflow.split("Name this build")[1].split("- name:")[0])

    def test_release_is_media_and_topbar_uses_the_app_icon(self):
        param = json.loads((ROOT / "sce_sys/param.json").read_text(encoding="utf-8"))
        self.assertEqual(param["applicationCategoryType"], 65536)
        self.assertEqual(param["contentBadgeType"], 2)
        self.assertNotIn("gameIntent", param)

        rml = (ROOT / "ui/main.rml").read_text(encoding="utf-8")
        self.assertIn(
            '<img id="brand-mark" src="icons/prosperotv.tga" width="56" height="56"',
            rml,
        )
        styles = (ROOT / "ui/styles/app.rcss").read_text(encoding="utf-8")
        self.assertIn(
            "#brand-mark { position: absolute; left: 64px; top: 20px; width: 56px; "
            "height: 56px; }",
            styles,
        )
        icon = (ROOT / "ui/icons/prosperotv.tga").read_bytes()
        self.assertEqual(len(icon), 18 + 56 * 56 * 4 + 26)
        self.assertEqual(icon[:3], b"\x00\x00\x02")
        self.assertEqual(int.from_bytes(icon[12:14], "little"), 56)
        self.assertEqual(int.from_bytes(icon[14:16], "little"), 56)
        self.assertEqual(icon[16:18], b"\x20\x28")

    def test_native_video_handoff_closes_loading_presenter_before_decoder_open(self):
        player = (ROOT / "src/iptv_player.cpp").read_text(encoding="utf-8")
        start = player.index("int AdapterOpen(")
        end = player.index("int AdapterVideo(", start)
        adapter_open = player[start:end]
        stop = adapter_open.index("iptv_native_agc_loading_stop();")
        shutdown = adapter_open.index("iptv_native_agc_present_shutdown();")
        backend = adapter_open.index("iptv_native_backend_open(")
        self.assertLess(stop, shutdown)
        self.assertLess(shutdown, backend)

    def test_presenter_rejects_implicit_geometry_switch_and_uses_unique_markers(self):
        presenter = (ROOT / "src/iptv_native_agc_present.c").read_text(encoding="utf-8")
        self.assertIn("static uint64_t render_sequence;", presenter)
        self.assertIn("++render_sequence << 8", presenter)
        self.assertNotIn("status[3] == (uint64_t)render_marker", presenter)
        geometry = presenter.index("presenter.output_width != output.width")
        initialize = presenter.index("if (!presenter.ready)", geometry)
        self.assertIn("return -7;", presenter[geometry:initialize])

    def test_deferred_flip_waits_before_source_or_command_reuse(self):
        presenter = (ROOT / "src/iptv_native_agc_present.c").read_text(encoding="utf-8")
        backend = (ROOT / "src/iptv_native_backend.c").read_text(encoding="utf-8")
        self.assertIn("return defer_flip ? 0 : iptv_native_agc_present_finish_frame();", presenter)
        self.assertIn("return iptv_native_agc_present_nv12(surface,", presenter)
        self.assertIn("state->pending_present_source == frame_slot", backend)
        self.assertLess(
            backend.index("result = complete_pending_presentation(state);", backend.index("static int32_t present_video_output")),
            backend.index("result = iptv_native_agc_present_yuv_deferred("),
        )

    def test_hevc_reserves_six_decoder_picture_buffers_at_every_resolution(self):
        backend = (ROOT / "src/iptv_native_backend.c").read_text(encoding="utf-8")
        self.assertIn(
            "state->config.codec == IPTV_NATIVE_CODEC_HEVC) "
            "decoder_config.max_dpb_frames = 6;",
            " ".join(backend.split()),
        )

    def test_probe_records_first_hevc_headers_and_decoder_output_error(self):
        player = (ROOT / "src/iptv_player.cpp").read_text(encoding="utf-8")
        stream = (ROOT / "src/iptv_stream.cpp").read_text(encoding="utf-8")
        backend = (ROOT / "src/iptv_native_backend.c").read_text(encoding="utf-8")
        self.assertIn('hevc_parameter_mask(impl->video_es.data, bytes)', stream)
        self.assertIn('state->telemetry.decoder_output_error = output.error;', backend)
        self.assertIn('first_rap_hevc_parameter_mask=0x%x\\n', player)
        self.assertIn('"audio_stream_type=0x%02x\\naudio_pid=%u\\naudio_frames=%llu\\n"', player)

    def test_live_tv_back_and_source_layout_are_kept_simple(self):
        app = (ROOT / "src/iptv_app.cpp").read_text(encoding="utf-8")
        circle = app.index(
            "if (event.key == IptvInputKey::Circle)\n"
            "    {\n"
            "        if (error_retries_playback_)"
        )
        l1 = app.index("if (event.key == IptvInputKey::L1", circle)
        circle_handler = app[circle:l1]
        self.assertIn("page_offset_ = 0;", circle_handler)
        self.assertIn("focus_target_ = FocusTarget::Group;", circle_handler)
        self.assertIn("focus_slot_ = selected_group_;", circle_handler)
        self.assertNotIn("FocusTarget::LiveSource", app)

        rml = (ROOT / "ui/main.rml").read_text(encoding="utf-8")
        self.assertIn('<div id="source-slot-0" class="rail-item selected">', rml)
        self.assertIn('<div id="source-slot-1" class="rail-item hidden">', rml)
        self.assertIn('<div id="source-slot-2" class="rail-item hidden">', rml)
        self.assertIn('id="source-management-name-2">Add an Xtream Codes account', rml)
        self.assertIn('id="source-management-action-1" class="source-action"', rml)
        self.assertIn('id="source-management-action-2" class="source-action"', rml)
        self.assertIn('id="triangle-hint-label">Search', rml)
        self.assertIn('screen_ == Screen::Sources ? "Add / Edit source" : "Search"', app)

        styles = (ROOT / "ui/styles/app.rcss").read_text(encoding="utf-8")
        self.assertIn("#source-region { left: 0px; width: 299px; }", styles)
        self.assertIn("#group-region { left: 315px; width: 931px; }", styles)

    def test_xtream_password_uses_masked_native_ime(self):
        ime = (ROOT / "src/iptv_ime.c").read_text(encoding="utf-8")
        app = (ROOT / "src/iptv_app.cpp").read_text(encoding="utf-8")
        self.assertIn("#define SCE_IME_OPTION_PASSWORD UINT32_C(0x00000004)", ime)
        self.assertIn(".option = requested_option", ime)
        self.assertIn('iptv_ime_request_password("Xtream password"', app)
        self.assertIn("SCE_IME_ENTER_LABEL_SEARCH", ime)
        self.assertIn(".enter_label = requested_enter_label", ime)
        self.assertNotIn(".enter_label = 2", ime)


if __name__ == "__main__":
    unittest.main()
