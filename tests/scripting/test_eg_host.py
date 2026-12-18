# -*- coding: utf-8 -*-
"""Tests for scripting/eg_host.py running real ar_lang scripts against fake_eg."""

import os
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(ROOT, "scripting"))
sys.path.insert(0, os.path.join(ROOT, "third_party"))

import fake_eg  # noqa: E402

sys.modules["_eg"] = fake_eg

import eg_host  # noqa: E402


class HostTestCase(unittest.TestCase):
    def setUp(self):
        fake_eg.reset()
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.addCleanup(eg_host.end)

    def script(self, name, source):
        path = os.path.join(self.dir.name, name)
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(source)
        return name

    def run_ticks(self, attachments, ticks=1, dt=0.5):
        eg_host.begin(self.dir.name, attachments)
        for _ in range(ticks):
            eg_host.tick(dt)

    def errors(self):
        return [text for level, text in fake_eg.logs if level == eg_host.LOG_ERROR]


class LifecycleTests(HostTestCase):
    def test_start_and_update_hooks_run_with_delta(self):
        cube = fake_eg.add("Cube")
        name = self.script("move.ar", (
            "دالة عند_البدء():\n"
            "    الكائن.الموضع.س = 10\n"
            "\n"
            "دالة عند_التحديث(د):\n"
            "    الكائن.الموضع.ص = الكائن.الموضع.ص + د * 4\n"
        ))
        self.run_ticks([(cube, name)], ticks=3, dt=0.5)
        self.assertEqual(fake_eg.get_vec(cube, 0), (10.0, 6.0, 0.0))
        self.assertEqual(self.errors(), [])

    def test_english_hook_names_and_aliases_work(self):
        cube = fake_eg.add("Cube")
        name = self.script("en.ar", (
            "دالة on_update(dt):\n"
            "    this.position.x = this.position.x + dt\n"
            "    this.rotation.set(1, 2, 3)\n"
        ))
        self.run_ticks([(cube, name)], ticks=2, dt=0.25)
        self.assertEqual(fake_eg.get_vec(cube, 0)[0], 0.5)
        self.assertEqual(fake_eg.get_vec(cube, 1), (1.0, 2.0, 3.0))

    def test_hook_without_parameters_is_accepted(self):
        cube = fake_eg.add("Cube")
        name = self.script("noargs.ar", (
            "دالة عند_التحديث():\n"
            "    الكائن.الحجم.تعيين(2, 2, 2)\n"
        ))
        self.run_ticks([(cube, name)])
        self.assertEqual(fake_eg.get_vec(cube, 2), (2.0, 2.0, 2.0))
        self.assertEqual(self.errors(), [])

    def test_module_level_code_runs_once_at_start(self):
        cube = fake_eg.add("Cube")
        name = self.script("top.ar", "الكائن.الموضع.تعيين(1, 2, 3)\n")
        self.run_ticks([(cube, name)], ticks=4)
        self.assertEqual(fake_eg.get_vec(cube, 0), (1.0, 2.0, 3.0))

    def test_elapsed_and_delta_helpers(self):
        cube = fake_eg.add("Cube")
        name = self.script("clock.ar", (
            "دالة عند_التحديث(د):\n"
            "    الكائن.الموضع.س = الوقت()\n"
            "    الكائن.الموضع.ص = الفرق_الزمني()\n"
        ))
        self.run_ticks([(cube, name)], ticks=4, dt=0.25)
        self.assertEqual(fake_eg.get_vec(cube, 0), (1.0, 0.25, 0.0))

    def test_end_is_idempotent_and_stops_updates(self):
        cube = fake_eg.add("Cube")
        name = self.script("t.ar", "دالة عند_التحديث(د):\n    الكائن.الموضع.س = 9\n")
        eg_host.begin(self.dir.name, [(cube, name)])
        eg_host.end()
        eg_host.end()
        eg_host.tick(0.1)
        self.assertEqual(fake_eg.get_vec(cube, 0)[0], 0.0)


class SceneAccessTests(HostTestCase):
    def test_find_objects_and_names(self):
        fake_eg.add("Floor")
        target = fake_eg.add("Target", position=(5, 0, 0))
        me = fake_eg.add("Me")
        name = self.script("find.ar", (
            "دالة عند_التحديث(د):\n"
            "    هدف = ابحث(\"Target\")\n"
            "    الكائن.الموضع = هدف.الموضع\n"
            "    اطبع(\"found\", هدف.الاسم, len(الكائنات()))\n"
            "    اطبع(ابحث(\"nope\") == لاشيء)\n"
        ))
        self.run_ticks([(me, name)])
        self.assertEqual(fake_eg.get_vec(me, 0), fake_eg.get_vec(target, 0))
        self.assertIn((eg_host.LOG_INFO, "found Target 3"), fake_eg.logs)
        self.assertIn((eg_host.LOG_INFO, "True"), fake_eg.logs)

    def test_color_is_clamped_and_assignable_from_tuple(self):
        cube = fake_eg.add("Cube")
        name = self.script("color.ar", (
            "دالة عند_البدء():\n"
            "    الكائن.اللون = (2, 0.5, -1)\n"
        ))
        self.run_ticks([(cube, name)])
        self.assertEqual(fake_eg.get_vec(cube, 3), (1.0, 0.5, 0.0))

    def test_vector_iteration_indexing_and_translate(self):
        cube = fake_eg.add("Cube", position=(1, 2, 3))
        name = self.script("vec.ar", (
            "دالة عند_البدء():\n"
            "    س، ص، ع = الكائن.الموضع\n"
            "    الكائن.الموضع.ازاحة(س, ص, ع)\n"
            "    الكائن.الدوران.ع = الكائن.الموضع[0]\n"
        ))
        self.run_ticks([(cube, name)])
        self.assertEqual(fake_eg.get_vec(cube, 0), (2.0, 4.0, 6.0))
        self.assertEqual(fake_eg.get_vec(cube, 1), (0.0, 0.0, 2.0))
        self.assertEqual(self.errors(), [])


class IsolationTests(HostTestCase):
    def test_same_script_on_two_objects_keeps_separate_state(self):
        a = fake_eg.add("A")
        b = fake_eg.add("B")
        name = self.script("count.ar", (
            "عداد = [0]\n"
            "دالة عند_التحديث(د):\n"
            "    عداد[0] = عداد[0] + 1\n"
            "    الكائن.الموضع.س = عداد[0]\n"
        ))
        eg_host.begin(self.dir.name, [(a, name), (b, name)])
        eg_host.tick(0.1)
        eg_host.tick(0.1)
        self.assertEqual(fake_eg.get_vec(a, 0)[0], 2.0)
        self.assertEqual(fake_eg.get_vec(b, 0)[0], 2.0)
        self.assertEqual(self.errors(), [])

    def test_failing_script_is_disabled_and_others_keep_running(self):
        bad = fake_eg.add("Bad")
        good = fake_eg.add("Good")
        bad_name = self.script("bad.ar", (
            "دالة عند_التحديث(د):\n"
            "    الكائن.الموضع.س = 1 / 0\n"
        ))
        good_name = self.script("good.ar", (
            "دالة عند_التحديث(د):\n"
            "    الكائن.الموضع.س = الكائن.الموضع.س + 1\n"
        ))
        self.run_ticks([(bad, bad_name), (good, good_name)], ticks=3)
        self.assertEqual(fake_eg.get_vec(good, 0)[0], 3.0)
        failures = [text for text in self.errors() if "on_update failed" in text]
        self.assertEqual(len(failures), 1, "a failing script reports once, then stays off")
        self.assertIn("bad.ar", failures[0])

    def test_failure_in_start_hook_disables_update(self):
        cube = fake_eg.add("Cube")
        name = self.script("s.ar", (
            "دالة عند_البدء():\n"
            "    س = 1 / 0\n"
            "دالة عند_التحديث(د):\n"
            "    الكائن.الموضع.س = 5\n"
        ))
        self.run_ticks([(cube, name)], ticks=2)
        self.assertEqual(fake_eg.get_vec(cube, 0)[0], 0.0)
        self.assertTrue(any("on_start failed" in text for text in self.errors()))


class ErrorReportingTests(HostTestCase):
    def test_missing_script_file_is_reported(self):
        cube = fake_eg.add("Cube")
        self.run_ticks([(cube, "does_not_exist.ar")])
        self.assertTrue(any("script file not found" in text for text in self.errors()))

    def test_syntax_error_is_reported_with_diagnostics(self):
        cube = fake_eg.add("Cube")
        name = self.script("syntax.ar", "اذا :\n")
        self.run_ticks([(cube, name)])
        self.assertTrue(any("load failed" in text for text in self.errors()))

    def test_unknown_name_is_a_compile_error_but_injected_names_are_known(self):
        cube = fake_eg.add("Cube")
        name = self.script("unknown.ar", (
            "دالة عند_التحديث(د):\n"
            "    اسم_غير_معرف.شيء = 1\n"
        ))
        self.run_ticks([(cube, name)])
        self.assertTrue(any("load failed" in text for text in self.errors()))

    def test_object_removed_mid_session_raises_inside_the_script(self):
        cube = fake_eg.add("Cube")
        name = self.script("gone.ar", (
            "دالة عند_التحديث(د):\n"
            "    الكائن.الموضع.س = 1\n"
        ))
        eg_host.begin(self.dir.name, [(cube, name)])
        del fake_eg.objects[cube]
        eg_host.tick(0.1)
        self.assertTrue(any("no longer exists" in text for text in self.errors()))

    def test_print_goes_to_the_console_log(self):
        cube = fake_eg.add("Cube")
        name = self.script("print.ar", (
            "دالة عند_البدء():\n"
            "    اطبع(\"مرحبا\", 42)\n"
            "    سجل(\"direct\")\n"
        ))
        self.run_ticks([(cube, name)])
        self.assertIn((eg_host.LOG_INFO, "مرحبا 42"), fake_eg.logs)
        self.assertIn((eg_host.LOG_INFO, "direct"), fake_eg.logs)

    def test_streams_are_restored_after_end(self):
        before = (sys.stdout, sys.stderr)
        eg_host.begin(self.dir.name, [])
        self.assertIsNot(sys.stdout, before[0])
        eg_host.end()
        self.assertEqual((sys.stdout, sys.stderr), before)


class WatchdogTests(HostTestCase):
    def test_every_script_call_is_armed_and_disarmed(self):
        cube = fake_eg.add("Cube")
        name = self.script("w.ar", (
            "دالة عند_البدء():\n"
            "    الكائن.الموضع.س = 1\n"
            "دالة عند_التحديث(د):\n"
            "    الكائن.الموضع.ص = 1\n"
        ))
        self.run_ticks([(cube, name)], ticks=3)
        # module body + start hook + 3 updates
        self.assertEqual(fake_eg.armed, 5)
        self.assertEqual(fake_eg.armed, fake_eg.disarmed)

    def test_disarm_runs_even_when_the_script_fails(self):
        cube = fake_eg.add("Cube")
        name = self.script("f.ar", "دالة عند_التحديث(د):\n    س = 1 / 0\n")
        self.run_ticks([(cube, name)])
        self.assertEqual(fake_eg.armed, fake_eg.disarmed)

    def test_timeout_cannot_be_swallowed_by_the_script_and_disables_only_it(self):
        slow = fake_eg.add("Slow")
        good = fake_eg.add("Good")

        real_get_name = fake_eg.get_name

        def interrupting_get_name(object_id):
            # stands in for the C++ watchdog's asynchronous exception
            if object_id == slow:
                raise fake_eg.ScriptTimeout()
            return real_get_name(object_id)

        fake_eg.get_name = interrupting_get_name
        self.addCleanup(setattr, fake_eg, "get_name", real_get_name)
        slow_name = self.script("slow.ar", (
            "دالة عند_التحديث(د):\n"
            "    حاول:\n"
            "        الكائن.الاسم\n"
            "    امسك:\n"
            "        الكائن.الموضع.س = 99\n"
        ))
        good_name = self.script("good2.ar", (
            "دالة عند_التحديث(د):\n"
            "    الكائن.الموضع.س = الكائن.الموضع.س + 1\n"
        ))
        eg_host.begin(self.dir.name, [(slow, slow_name), (good, good_name)])
        eg_host.tick(0.1)
        eg_host.tick(0.1)
        self.assertEqual(fake_eg.get_vec(slow, 0)[0], 0.0, "a script's own handler must not see it")
        self.assertEqual(fake_eg.get_vec(good, 0)[0], 2.0)
        texts = [t for level, t in fake_eg.logs if level == eg_host.LOG_ERROR]
        self.assertTrue(any("time limit" in t for t in texts))
        self.assertEqual(fake_eg.armed, fake_eg.disarmed)


class ExampleScriptTests(HostTestCase):
    def test_bundled_examples_compile_and_run(self):
        examples = os.path.join(ROOT, "examples", "scripts")
        names = sorted(n for n in os.listdir(examples) if n.endswith(".ar"))
        self.assertTrue(names, "examples/scripts must contain at least one script")
        for name in names:
            with self.subTest(script=name):
                fake_eg.reset()
                cube = fake_eg.add("Cube", position=(0, 1, 0))
                fake_eg.add("Other")
                eg_host.begin(examples, [(cube, name)])
                for _ in range(10):
                    eg_host.tick(1.0 / 60.0)
                eg_host.end()
                self.assertEqual(
                    [t for level, t in fake_eg.logs if level == eg_host.LOG_ERROR], [])


if __name__ == "__main__":
    unittest.main()
