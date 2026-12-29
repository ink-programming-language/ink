"""Negative and positive tests for the Stage 0–5 CTest and diagnostic checks."""

from contextlib import redirect_stdout
from io import BytesIO, StringIO
from pathlib import Path
import tempfile
import unittest

from check_docs import parse_token_def
from check_frontend_dependencies import check_source_boundaries, strip_comments_keep_include_strings
from check_stage0_coverage import DiagnosticEntry, check_stage1_assertions, check_frontend_diagnostic_registries, check_inventory, collect_declared_tests, collect_declared_tests_from_text, parse_ctest_junit, strip_cpp_comments_and_strings


class Stage0CoverageTest(unittest.TestCase):
    def test_rejects_duplicate_owners_and_fields(self):
        from check_stage0_coverage import parse_coverage_manifest

        for text in ('{"Suite.Test": {}, "Suite.Test": {}}', '{"Suite.Test": {"diagnostics": ["INK-S0211"], "diagnostics": []}}'):
            with self.subTest(text=text), self.assertRaisesRegex(ValueError, "duplicate coverage manifest key"):
                parse_coverage_manifest(text)

    def test_stage2_requires_real_owner_rule_and_assertion(self):
        from check_stage0_coverage import check_stage_manifest_assertions

        manifest = {"Member.Duplicate": {"task": "2.1", "rule": "basic-namespace-single", "layer": "diagnostic", "diagnostics": ["INK-S0211"]}}
        declared = set(manifest)
        rules = {"basic-namespace-single"}
        defined = {"INK-S0211", "INK-S0210"}
        run = parse_ctest_junit(BytesIO(b'<testsuite><testcase name="Member.Duplicate"><system-out>INK_CHECKED_DIAGNOSTIC INK-S0211</system-out></testcase></testsuite>'))

        def check():
            return check_stage_manifest_assertions(2, manifest, declared, set(), declared, run, defined, rules)

        self.assertFalse(check())
        manifest["Member.Duplicate"]["diagnostics"] = ["INK-S0210"]
        self.assertIn("UNCOVERED_STAGE2_DIAGNOSTIC: INK-S0210 in Member.Duplicate", check())
        manifest["Member.Duplicate"]["diagnostics"] = ["INK-S0211"]
        rules.clear()
        self.assertIn("INVALID_STAGE2_RULE: Member.Duplicate basic-namespace-single", check())
        rules.add("basic-namespace-single")
        self.assertFalse(check())

    def test_stage2_rejects_unregistered_unexecuted_skipped_and_failed_owners(self):
        from check_stage0_coverage import check_stage_manifest_assertions

        owner = "Materialize.Union"
        manifest = {owner: {"task": "2.2", "rule": "ct-materialize", "layer": "component"}}
        for registered, case, mismatch in (
            (set(), "", "MISSING_REGISTRATION"),
            ({owner}, "", "UNEXECUTED_TEST"),
            ({owner}, '<testcase name="Materialize.Union"><skipped/></testcase>', "SKIPPED_TEST"),
            ({owner}, '<testcase name="Materialize.Union"><failure/></testcase>', "FAILED_TEST"),
        ):
            with self.subTest(case=case, mismatch=mismatch):
                run = parse_ctest_junit(BytesIO(f"<testsuite>{case}</testsuite>".encode()))
                errors = check_inventory({owner}, registered, run, set())
                self.assertIn(f"{mismatch}: {owner}", errors)
                errors = check_stage_manifest_assertions(2, manifest, {owner}, set(), registered, run, set(), {"ct-materialize"})
                self.assertIn(f"STAGE2_OWNER_NOT_PASSED: {owner}", errors)

    def test_stage2_cross_configuration_distinguishes_native_and_object_tests(self):
        source = "#if INK_TEST_CAN_RUN_HOST\n// Execute the process.\nTEST(A, Run)\n#elif INK_LLVM_HAS_X86\n// Inspect the COFF relocation.\nTEST(A, Coff)\n#endif\n"
        active, excluded, errors = collect_declared_tests_from_text(source, "abi.cpp", True, True, True, False)
        self.assertEqual(active, {"A.Coff"})
        self.assertEqual(excluded, {"A.Run"})
        self.assertFalse(errors)

    def test_stage2_reports_only_layers_reached_in_this_configuration(self):
        from check_stage0_coverage import check_stage_manifest_assertions, report_stage_manifest

        native = {"task": "2.5", "rule": "drop-order", "layer": "native"}
        manifest = {
            "Mixed.Guard": dict(native, without_host="object"),
            "Host.Archive": native,
            "Driver.C11": dict(native, layer="component"),
            "Target.Object": dict(native, layer="object"),
        }
        for can_run_host in (True, False):
            excluded = set() if can_run_host else {"Host.Archive"}
            active = set(manifest) - excluded
            cases = "".join(f'<testcase name="{name}"/>' for name in active)
            run = parse_ctest_junit(BytesIO(f"<testsuite>{cases}</testsuite>".encode()))
            run.layers["Target.Object"] = {"object"}
            run.layers["Mixed.Guard"] = {"native" if can_run_host else "object"}
            if can_run_host:
                run.layers["Host.Archive"] = {"native"}
            errors = check_stage_manifest_assertions(2, manifest, active, excluded, active, run, set(), {"drop-order"}, can_run_host=can_run_host)
            self.assertFalse(errors)
            with redirect_stdout(StringIO()) as output:
                report_stage_manifest(2, manifest, run, can_run_host, 0)
            report = output.getvalue()
            self.assertIn("[component] Driver.C11 passed", report)
            self.assertIn("[object] Target.Object passed", report)
            if can_run_host:
                self.assertIn("[native] Mixed.Guard passed", report)
                self.assertIn("4 CTest passes, 4 expected layers verified, 0 unverified", report)
            else:
                self.assertIn("[object] Mixed.Guard passed (native unverified, no native execution)", report)
                self.assertIn("[unverified] Host.Archive native unverified (excluded by configuration)", report)
                self.assertIn("3 CTest passes, 2 expected layers verified, 2 unverified (1 lower-layer passes, 1 excluded)", report)

    def test_stage2_rejects_invented_cross_evidence_and_missing_registration(self):
        from check_stage0_coverage import check_stage_manifest_assertions, stage_evidence

        owner = "Mixed.Guard"
        entry = {"task": "2.5", "rule": "drop-order", "layer": "native"}
        run = parse_ctest_junit(BytesIO(b'<testsuite><testcase name="Mixed.Guard"/></testsuite>'))

        def check(registered):
            return check_stage_manifest_assertions(2, {owner: entry}, {owner}, set(), registered, run, set(), {"drop-order"}, can_run_host=False)

        self.assertIsNone(stage_evidence(entry, True, False, {"ir"}))
        self.assertIn(f"STAGE2_OWNER_NOT_PASSED: {owner}", check(set()))
        for layer, fallback in (("native", "native"), ("native", "other"), ("component", "object")):
            entry.update(layer=layer, without_host=fallback)
            self.assertIn(f"INVALID_STAGE2_WITHOUT_HOST: {owner}", check({owner}))
        entry.update(layer="native", without_host="ir")
        self.assertIsNone(stage_evidence(entry, False, False, {"ir"}))
        self.assertEqual(stage_evidence(entry, True, False, {"ir"}), "ir")
        self.assertFalse(check({owner}))
        del entry["without_host"]
        entry["diagnostics"] = ["INK-S0211"]
        self.assertIn(f"UNVERIFIED_STAGE2_DIAGNOSTIC_OWNER: {owner}", check({owner}))

    def test_stage2_checks_marked_tests_in_both_directions(self):
        from check_stage0_coverage import check_stage_manifest_assertions

        source = '''
const auto text = R"ink(
// drop-order. A fixture string is not a test.
TEST(Fake, InString) {}
)ink";
// An earlier test mentioning drop-order in prose.
TEST(Legacy, Plain) {}
// drop-order. Owned by Stage 1.
TEST(Legacy, Tracked) {}
// drop-order. Observe the live member
// before the outer cleanup.
TEST(Mixed, Guard) {}
#if INK_TEST_CAN_RUN_HOST
// arch-sema-query: check a conditional rule.
TEST(Host, Only) {}
#endif
'''
        markers = {}
        active, excluded, errors = collect_declared_tests_from_text(source, "guard.cpp", False, True, can_run_host=False, rule_markers=markers)
        self.assertFalse(errors)
        cases = "".join(f'<testcase name="{name}"/>' for name in active)
        run = parse_ctest_junit(BytesIO(f"<testsuite>{cases}</testsuite>".encode()))
        entry = {"task": "2.5", "rule": "drop-order", "layer": "native"}
        manifest = {"Mixed.Guard": dict(entry, without_host="object"), "Host.Only": entry}

        def check():
            return check_stage_manifest_assertions(2, manifest, active, excluded, active, run, set(), {"drop-order"}, can_run_host=False, rule_markers=markers, other_owners={"Legacy.Tracked"})

        self.assertFalse(check())
        del manifest["Mixed.Guard"]
        self.assertEqual(check(), ["MISSING_STAGE2_OWNER: Mixed.Guard (drop-order)"])
        del manifest["Host.Only"]
        self.assertIn("MISSING_STAGE2_OWNER: Host.Only (arch-sema-query)", check())

    def test_stage_evidence_requires_observation_in_passing_owner(self):
        from check_stage0_coverage import check_stage_manifest_assertions, stage_evidence

        entry = {"task": "3.6", "rule": "basic-init-order", "layer": "native", "without_host": "object"}
        owner = "Startup.Native"
        run = parse_ctest_junit(BytesIO(b'<testsuite><testcase name="Startup.Native"><system-out>INK_CHECKED_LAYER object</system-out></testcase><testcase name="Other.Native"><system-out>INK_CHECKED_LAYER native</system-out></testcase></testsuite>'))
        args = ({owner: entry}, {owner}, set(), {owner}, run, set(), {"basic-init-order", "drop-order"})
        self.assertIn("MISSING_STAGE3_LAYER_EVIDENCE: Startup.Native native", check_stage_manifest_assertions(3, *args))
        self.assertFalse(check_stage_manifest_assertions(3, *args, can_run_host=False))
        self.assertIsNone(stage_evidence(entry, False, True, {"native"}))
        self.assertIsNone(stage_evidence(entry, True, False, {"ir"}))
        self.assertIsNone(stage_evidence(dict(entry, layer="hir"), True, True, {"source"}))
        run.layers[owner].add("native")
        self.assertFalse(check_stage_manifest_assertions(3, *args))
        errors = check_stage_manifest_assertions(3, *args, rule_markers={owner: "drop-order"})
        self.assertTrue(any("RULE_MISMATCH" in error for error in errors))

    def test_stage3_rejects_wrong_expected_unregistered_unexecuted_and_skipped(self):
        from check_stage0_coverage import check_stage_manifest_assertions, report_stage_manifest

        owner = "Stage3InitSchedulerTest.Cycle"
        manifest = {owner: {"task": "3.6", "rule": "basic-init-order", "layer": "diagnostic", "diagnostics": ["INK-S0965"]}}
        rules = {"basic-init-order"}
        defined = {"INK-S0965", "INK-S0966"}
        ok_run = parse_ctest_junit(BytesIO(b'<testsuite><testcase name="Stage3InitSchedulerTest.Cycle"><system-out>INK_CHECKED_DIAGNOSTIC INK-S0965</system-out></testcase></testsuite>'))
        self.assertFalse(check_stage_manifest_assertions(3, manifest, {owner}, set(), {owner}, ok_run, defined, rules))

        # Wrong expected diagnostic code is caught.
        wrong_manifest = {owner: {"task": "3.6", "rule": "basic-init-order", "layer": "diagnostic", "diagnostics": ["INK-S0966"]}}
        self.assertIn("UNCOVERED_STAGE3_DIAGNOSTIC: INK-S0966 in Stage3InitSchedulerTest.Cycle", check_stage_manifest_assertions(3, wrong_manifest, {owner}, set(), {owner}, ok_run, defined, rules))

        # Invalid Stage 3 task is caught.
        bad_task = {owner: {"task": "2.5", "rule": "basic-init-order", "layer": "diagnostic", "diagnostics": ["INK-S0965"]}}
        self.assertIn(f"INVALID_STAGE3_TASK: {owner}", check_stage_manifest_assertions(3, bad_task, {owner}, set(), {owner}, ok_run, defined, rules))

        # Missing registration, unexecuted, and skipped tests are each caught.
        for registered, case, mismatch in (
            (set(), "", "MISSING_REGISTRATION"),
            ({owner}, "", "UNEXECUTED_TEST"),
            ({owner}, '<testcase name="Stage3InitSchedulerTest.Cycle"><skipped/></testcase>', "SKIPPED_TEST"),
        ):
            with self.subTest(mismatch=mismatch):
                run = parse_ctest_junit(BytesIO(f"<testsuite>{case}</testsuite>".encode()))
                self.assertIn(f"{mismatch}: {owner}", check_inventory({owner}, registered, run, set()))
                self.assertIn(f"STAGE3_OWNER_NOT_PASSED: {owner}", check_stage_manifest_assertions(3, manifest, {owner}, set(), registered, run, defined, rules))

        with redirect_stdout(StringIO()) as output:
            report_stage_manifest(3, manifest, ok_run, True, 1)
        self.assertIn("OK: 1 Stage 3 diagnostics, 1 CTest passes, 1 expected layers verified, 0 unverified", output.getvalue())

    def test_stage4_rejects_wrong_expected_unregistered_unexecuted_and_skipped(self):
        from check_stage0_coverage import check_stage_manifest_assertions, report_stage_manifest

        owner = "Stage4CoreRangeIntegrationTest.SixRangeSubscriptsDynamicVarRejectedAndBoundsChecks"
        manifest = {owner: {"task": "4.7", "rule": "op-indexing-slicing", "layer": "diagnostic", "diagnostics": ["INK-S0933"]}}
        rules = {"op-indexing-slicing"}
        defined = {"INK-S0933", "INK-S0934"}
        ok_run = parse_ctest_junit(BytesIO(f'<testsuite><testcase name="{owner}"><system-out>INK_CHECKED_DIAGNOSTIC INK-S0933</system-out></testcase></testsuite>'.encode()))
        self.assertFalse(check_stage_manifest_assertions(4, manifest, {owner}, set(), {owner}, ok_run, defined, rules))

        wrong_manifest = {owner: {"task": "4.7", "rule": "op-indexing-slicing", "layer": "diagnostic", "diagnostics": ["INK-S0934"]}}
        self.assertIn(f"UNCOVERED_STAGE4_DIAGNOSTIC: INK-S0934 in {owner}", check_stage_manifest_assertions(4, wrong_manifest, {owner}, set(), {owner}, ok_run, defined, rules))

        bad_task = {owner: {"task": "3.6", "rule": "op-indexing-slicing", "layer": "diagnostic", "diagnostics": ["INK-S0933"]}}
        self.assertIn(f"INVALID_STAGE4_TASK: {owner}", check_stage_manifest_assertions(4, bad_task, {owner}, set(), {owner}, ok_run, defined, rules))

        for registered, case, mismatch in (
            (set(), "", "MISSING_REGISTRATION"),
            ({owner}, "", "UNEXECUTED_TEST"),
            ({owner}, f'<testcase name="{owner}"><skipped/></testcase>', "SKIPPED_TEST"),
        ):
            with self.subTest(mismatch=mismatch):
                run = parse_ctest_junit(BytesIO(f"<testsuite>{case}</testsuite>".encode()))
                self.assertIn(f"{mismatch}: {owner}", check_inventory({owner}, registered, run, set()))
                self.assertIn(f"STAGE4_OWNER_NOT_PASSED: {owner}", check_stage_manifest_assertions(4, manifest, {owner}, set(), registered, run, defined, rules))

        with redirect_stdout(StringIO()) as output:
            report_stage_manifest(4, manifest, ok_run, True, 1)
        self.assertIn("OK: 1 Stage 4 diagnostics, 1 CTest passes, 1 expected layers verified, 0 unverified", output.getvalue())

    def test_stage5_rejects_wrong_expected_unregistered_unexecuted_and_skipped(self):
        from check_stage0_coverage import check_stage_manifest_assertions, report_stage_manifest

        owner = "Stage5OptionalTest.OptionalInkVerbatimAndInvertedCompileErrors"
        manifest = {owner: {"task": "5.5", "rule": "type-optional", "layer": "diagnostic", "diagnostics": ["INK-S0970"]}}
        rules = {"type-optional"}
        defined = {"INK-S0970", "INK-S0820"}
        ok_run = parse_ctest_junit(BytesIO(f'<testsuite><testcase name="{owner}"><system-out>INK_CHECKED_DIAGNOSTIC INK-S0970</system-out></testcase></testsuite>'.encode()))
        self.assertFalse(check_stage_manifest_assertions(5, manifest, {owner}, set(), {owner}, ok_run, defined, rules))

        wrong_manifest = {owner: {"task": "5.5", "rule": "type-optional", "layer": "diagnostic", "diagnostics": ["INK-S0820"]}}
        self.assertIn(f"UNCOVERED_STAGE5_DIAGNOSTIC: INK-S0820 in {owner}", check_stage_manifest_assertions(5, wrong_manifest, {owner}, set(), {owner}, ok_run, defined, rules))

        bad_task = {owner: {"task": "4.7", "rule": "type-optional", "layer": "diagnostic", "diagnostics": ["INK-S0970"]}}
        self.assertIn(f"INVALID_STAGE5_TASK: {owner}", check_stage_manifest_assertions(5, bad_task, {owner}, set(), {owner}, ok_run, defined, rules))

        for registered, case, mismatch in (
            (set(), "", "MISSING_REGISTRATION"),
            ({owner}, "", "UNEXECUTED_TEST"),
            ({owner}, f'<testcase name="{owner}"><skipped/></testcase>', "SKIPPED_TEST"),
        ):
            with self.subTest(mismatch=mismatch):
                run = parse_ctest_junit(BytesIO(f"<testsuite>{case}</testsuite>".encode()))
                self.assertIn(f"{mismatch}: {owner}", check_inventory({owner}, registered, run, set()))
                self.assertIn(f"STAGE5_OWNER_NOT_PASSED: {owner}", check_stage_manifest_assertions(5, manifest, {owner}, set(), registered, run, defined, rules))

        with redirect_stdout(StringIO()) as output:
            report_stage_manifest(5, manifest, ok_run, True, 1)
        self.assertIn("OK: 1 Stage 5 diagnostics, 1 CTest passes, 1 expected layers verified, 0 unverified", output.getvalue())

    def test_stage2_requires_an_unambiguous_build_host_flag(self):
        from check_stage0_coverage import read_host_execution_flag

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cache = root / "CMakeCache.txt"
            cache.write_text("", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "missing CMake version"):
                read_host_execution_flag(root)
            cache.write_text("CMAKE_CACHE_MAJOR_VERSION:INTERNAL=4\nCMAKE_CACHE_MINOR_VERSION:INTERNAL=0\nCMAKE_CACHE_PATCH_VERSION:INTERNAL=1\n", encoding="utf-8")
            system = root / "CMakeFiles/4.0.1/CMakeSystem.cmake"
            system.parent.mkdir(parents=True)
            for flag, expected in (('"FALSE"', True), ("OFF", True), ('"TRUE"', False), ("1", False)):
                system.write_text(f"set(CMAKE_CROSSCOMPILING {flag})", encoding="utf-8")
                self.assertEqual(read_host_execution_flag(root), expected)
            for invalid in ("", "set(CMAKE_CROSSCOMPILING UNKNOWN)", "set(CMAKE_CROSSCOMPILING ON)\nset(CMAKE_CROSSCOMPILING OFF)"):
                system.write_text(invalid, encoding="utf-8")
                with self.assertRaisesRegex(ValueError, "CMAKE_CROSSCOMPILING"):
                    read_host_execution_flag(root)

    def check_case(self, case: str, registered: bool = True, all_defined: set[str] | None = None) -> list[str]:
        report = BytesIO(f"<testsuite>{case}</testsuite>".encode())
        run = parse_ctest_junit(report)
        return check_inventory({"T"}, {"T"} if registered else set(), run, {"INK-T0001"}, all_defined)

    def test_requires_successful_assertion(self):
        self.assertEqual(self.check_case('<testcase name="T"><system-out>INK_CHECKED_DIAGNOSTIC INK-T0001</system-out></testcase>'), [])
        for output in ("// INK-T0001", "DiagnosticKind::InvalidUtf8", "", "INK_CHECKED_DIAGNOSTIC INK-T0002"):
            with self.subTest(output=output):
                errors = self.check_case(f'<testcase name="T"><system-out>{output}</system-out></testcase>')
                self.assertIn("UNCOVERED_STAGE0_DIAGNOSTIC: INK-T0001", errors)

    def test_allows_registered_non_stage0_diagnostics_and_rejects_unregistered(self):
        ok_output = '<testcase name="T"><system-out>INK_CHECKED_DIAGNOSTIC INK-T0001\nINK_CHECKED_DIAGNOSTIC INK-S9901</system-out></testcase>'
        self.assertEqual(self.check_case(ok_output, all_defined={"INK-T0001", "INK-S9901"}), [])
        bad_output = '<testcase name="T"><system-out>INK_CHECKED_DIAGNOSTIC INK-T0001\nINK_CHECKED_DIAGNOSTIC INK-Z9999</system-out></testcase>'
        errors = self.check_case(bad_output, all_defined={"INK-T0001", "INK-S9901"})
        self.assertIn("UNREGISTERED_DIAGNOSTIC: INK-Z9999", errors)

    def test_rejects_truncated_assertion_output(self):
        with self.assertRaisesRegex(ValueError, "truncated CTest output"):
            self.check_case('<testcase name="T"><system-out>INK_CHECKED_DIAGNOSTIC INK-T0001\n[This part of the test output was removed since it exceeds the threshold of 1024 bytes.]</system-out></testcase>')

    def test_skipped_or_failed_case_does_not_contribute(self):
        for marker in ("skipped", "failure", "error"):
            with self.subTest(marker=marker):
                errors = self.check_case(f'<testcase name="T"><{marker}/><system-out>INK_CHECKED_DIAGNOSTIC INK-T0001</system-out></testcase>')
                self.assertIn("UNCOVERED_STAGE0_DIAGNOSTIC: INK-T0001", errors)
                self.assertIn("SKIPPED_TEST: T" if marker == "skipped" else "FAILED_TEST: T", errors)
        self.assertIn("SKIPPED_TEST: T", self.check_case('<testcase name="T" status="notrun"/>'))
        gtest_skip_errors = self.check_case('<testcase name="T" status="run"><system-out>[  SKIPPED ] T\nINK_CHECKED_DIAGNOSTIC INK-T0001</system-out></testcase>')
        self.assertIn("SKIPPED_TEST: T", gtest_skip_errors)
        self.assertIn("UNCOVERED_STAGE0_DIAGNOSTIC: INK-T0001", gtest_skip_errors)

    def test_missing_registration_and_wrong_run_are_distinct(self):
        self.assertIn("MISSING_REGISTRATION: T", self.check_case("", registered=False))
        errors = self.check_case('<testcase name="stale"/>')
        self.assertIn("UNEXECUTED_TEST: T", errors)
        self.assertIn("UNEXPECTED_EXECUTION: stale", errors)
        with self.assertRaises(ValueError):
            self.check_case('<testcase name="T"/><testcase name="T"/>')

    def test_removing_a_required_add_test_cannot_shrink_the_expected_inventory(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cmake = root / "src/testcase/CMakeLists.txt"
            cmake.parent.mkdir(parents=True)
            cmake.write_text("add_test(NAME FrontendDependencyBoundaryTest COMMAND check)\nadd_test(NAME Stage0CoverageCheckerTest COMMAND check)\n", encoding="utf-8")
            declared, _, errors = collect_declared_tests(root, [], True, True)
            self.assertEqual(errors, [])
            registered = {"FrontendDependencyBoundaryTest", "Stage0CoverageCheckerTest"}
            cases = "".join(f'<testcase name="{name}"/>' for name in registered)
            run = parse_ctest_junit(BytesIO(f"<testsuite>{cases}</testsuite>".encode()))
            self.assertEqual(check_inventory(declared, registered, run, set()), ["MISSING_REGISTRATION: DocsAndGrammarAlignmentTest"])

    def test_frontend_registry_checks_token_rows_parser_range_and_retired_code(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            docs = root / "docs/architecture/frontend"
            docs.mkdir(parents=True)
            (docs / "tokenizer.md").write_text("| `INK-T0001` | rule |\n| `INK-T0003` | ICE |\n", encoding="utf-8")
            (docs / "parser.md").write_text("`INK-P0001`–`INK-P0003`\n", encoding="utf-8")
            entries = [DiagnosticEntry("", 0, "Tokenizer", "INK-T0001", "", ""), DiagnosticEntry("", 0, "Tokenizer", "INK-T0003", "", "")]
            entries.extend(DiagnosticEntry("", 0, "Parser", f"INK-P{number:04d}", "", "") for number in range(1, 4))
            self.assertEqual(check_frontend_diagnostic_registries(root, entries), [])
            entries = [entry for entry in entries if entry.code not in {"INK-T0001", "INK-P0002"}]
            entries.append(DiagnosticEntry("", 0, "Preprocessor", "INK-PP0005", "", ""))
            errors = check_frontend_diagnostic_registries(root, entries)
            self.assertTrue(any("DIAG_MISSING_IN_DEF" in error and "INK-T0001" in error for error in errors))
            self.assertTrue(any("DIAG_MISSING_IN_DEF" in error and "INK-P0002" in error for error in errors))
            self.assertIn("RETIRED_DIAGNOSTIC: INK-PP0005", errors)

    def test_token_display_names_follow_keyword_spelling_and_are_unique(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "token.def"
            path.write_text('INK_KEYWORD(KwFuncPtr, "KW_FUNC_PTR", "func_ptr")\n', encoding="utf-8")
            self.assertEqual(parse_token_def(path).keywords, {"func_ptr"})
            path.write_text('INK_KEYWORD(KwYield, "KW_WHILE", "yield")\n', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "KW_YIELD"):
                parse_token_def(path)
            path.write_text('INK_TOKEN(Identifier, "IDENTIFIER")\nINK_SYMBOL(Dot, "IDENTIFIER", ".")\n', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "duplicate token display name"):
                parse_token_def(path)

    def test_declared_test_scanner_ignores_comments_and_raw_strings(self):
        source = '''
// Commented line test:
// TEST(Suite, CommentedLine) {}
/*
TEST(Suite, CommentedBlock) {}
*/
const char* Raw = R"ink(
TEST(Suite, InsideRawString) {}
)ink";
// Real test.
TEST(Suite, RealTest) {}
'''
        declared, excluded, errors = collect_declared_tests_from_text(source, "sample_test.cpp", True, True)
        self.assertEqual(declared, {"Suite.RealTest"})
        self.assertEqual(excluded, set())
        self.assertEqual(errors, [])

    def test_declared_test_scanner_handles_elif_and_unknown_ifdef(self):
        source = '''
#if defined(_WIN32)
// Windows test.
TEST(Suite, WinOnly) {}
#elif !defined(_WIN32)
// Posix test.
TEST(Suite, PosixOnly) {}
#else
// Never taken.
TEST(Suite, UnreachableElse) {}
#endif
#ifdef SOME_CUSTOM_FLAG
// Branch A.
TEST(Suite, CustomA) {}
#else
// Branch B.
TEST(Suite, CustomB) {}
#endif
'''
        declared_win, excluded_win, errors_win = collect_declared_tests_from_text(source, "cond_test.cpp", True, True)
        self.assertEqual(declared_win, {"Suite.WinOnly", "Suite.CustomA", "Suite.CustomB"})
        self.assertEqual(excluded_win, {"Suite.PosixOnly", "Suite.UnreachableElse"})
        self.assertEqual(errors_win, [])

        declared_posix, excluded_posix, errors_posix = collect_declared_tests_from_text(source, "cond_test.cpp", False, True)
        self.assertEqual(declared_posix, {"Suite.PosixOnly", "Suite.CustomA", "Suite.CustomB"})
        self.assertEqual(excluded_posix, {"Suite.WinOnly", "Suite.UnreachableElse"})
        self.assertEqual(errors_posix, [])

    def test_strip_cpp_preserves_code_after_digit_separators_and_handles_prefixed_literals(self):
        source = (
            "constexpr unsigned Mask = 0xFFFF'FFFFU; ink::sema::bad();\n"
            "constexpr int Sum = 1'000 + ink::hir::leak() + 2'000;\n"
            "constexpr char A = 'x'; constexpr char8_t B = u8'y'; constexpr wchar_t C = L'z';\n"
            "auto FOO_R = 1; auto After = ink::codegen::leak();\n"
            "const char* Hidden = R\"(ink::sema::inside_raw())\";\n"
        )
        stripped = strip_cpp_comments_and_strings(source)
        self.assertIn("ink::sema::bad()", stripped)
        self.assertIn("ink::hir::leak()", stripped)
        self.assertIn("ink::codegen::leak()", stripped)
        self.assertNotIn("ink::sema::inside_raw()", stripped)
        self.assertNotIn("'x'", stripped)
        self.assertNotIn("'y'", stripped)
        self.assertNotIn("'z'", stripped)

        kept_inc = strip_comments_keep_include_strings('#include "ink/core/config.h" // trailing\nconst char* S = "ink::sema::str";\n')
        self.assertIn('#include "ink/core/config.h"', kept_inc)
        self.assertNotIn("ink::sema::str", kept_inc)

    def test_stage1_new_header_emission_requires_passing_owner(self):
        from check_stage0_coverage import check_stage1_gaps, stage1_emission_sites

        entries = [
            DiagnosticEntry("Sample", 1, "Semantic", "INK-S0123", "User", "sample.def"),
            DiagnosticEntry("MetaBad", 2, "InkMeta", "INK-M0002", "User", "sample.def"),
            DiagnosticEntry("WsBad", 3, "Workspace", "INK-W0002", "User", "sample.def"),
            DiagnosticEntry("IndirectEmit", 4, "Semantic", "INK-S0124", "User", "sample.def"),
            DiagnosticEntry("SwitchOnly", 5, "CodeGen", "INK-G0004", "User", "sample.def"),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "src/include/ink/sema/test.hpp"
            source.parent.mkdir(parents=True)
            source.write_text(
                "emitError<core::DiagnosticKind::Sample>(); report<DiagnosticKind::MetaBad>(); makeDiagnostic<DiagnosticKind::WsBad>();\n"
                "auto K = core::DiagnosticKind::IndirectEmit;\n"
                "switch (K) { case core::DiagnosticKind::SwitchOnly: break; default: break; }\n"
                "if (K == core::DiagnosticKind::SwitchOnly) {}\n"
            )
            emitted = stage1_emission_sites(root, entries)
        self.assertEqual(emitted, {"INK-S0123", "INK-S0124", "INK-M0002", "INK-W0002"})
        self.assertEqual(check_stage1_gaps(emitted, set()), ["UNOWNED_STAGE1_DIAGNOSTIC: INK-M0002", "UNOWNED_STAGE1_DIAGNOSTIC: INK-S0123", "UNOWNED_STAGE1_DIAGNOSTIC: INK-S0124", "UNOWNED_STAGE1_DIAGNOSTIC: INK-W0002"])
        self.assertFalse(check_stage1_gaps(emitted, emitted))

    def test_registered_user_diagnostic_must_retain_emission(self):
        from check_stage0_coverage import DiagnosticEntry, check_registered_emissions

        entries = [
            DiagnosticEntry("Missing", 1, "Semantic", "INK-S0001", "User", "sample.def"),
            DiagnosticEntry("Invariant", 2, "Semantic", "INK-S9901", "InternalCompilerError", "sample.def"),
        ]
        self.assertEqual(check_registered_emissions(entries, set()), ["MISSING_DIAGNOSTIC_EMISSION: INK-S0001 Missing"])
        self.assertFalse(check_registered_emissions(entries, {"INK-S0001"}))

    def test_stage1_missing_diagnostic_assertion(self):
        run = parse_ctest_junit(BytesIO(b'<testsuite><testcase name="T"/></testsuite>'))
        errors = check_stage1_assertions({"T": ["INK-S0704"]}, {"T"}, {"T"}, run, {"INK-S0704"})
        self.assertIn("UNCOVERED_STAGE1_DIAGNOSTIC: INK-S0704 in T", errors)

    def test_stage1_wrong_code_or_test_does_not_satisfy_owner(self):
        run = parse_ctest_junit(BytesIO(b'<testsuite><testcase name="T"><system-out>INK_CHECKED_DIAGNOSTIC INK-G0003</system-out></testcase><testcase name="U"><system-out>INK_CHECKED_DIAGNOSTIC INK-G0001</system-out></testcase></testsuite>'))
        checks = {"T": ["INK-G0001"]}
        tests = {"T", "U"}
        self.assertTrue(check_stage1_assertions(checks, tests, tests, run, {"INK-G0001"}))
        run.checks["INK-G0001"].add("T")
        self.assertFalse(check_stage1_assertions(checks, tests, tests, run, {"INK-G0001"}))

    def test_stage1_checks_fragments_implementation_and_core_only_demangler(self):
        from check_frontend_dependencies import check_stage1_headers

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            for source, dependency in (
                ("src/include/ink/hir/a.hpp", "ink/sema/session/session.h"),
                ("src/include/ink/codegen/codegen_options.def", "ink/codegen/backend.h"),
                ("src/lib/hir/b.cpp", "ink/codegen/backend.h"),
                ("src/lib/toolchain/demangle/c.inc", "ink/frontend/context.h"),
                ("src/include/ink/toolchain/demangle/d.h", "ink/target/target_context.h"),
                ("src/lib/toolchain/demangle/e.cpp", "llvm/Support/LEB128.h"),
            ):
                path = root / source
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(f'#include "{dependency}"\n')
            errors = check_stage1_headers(root)
            self.assertEqual(len(errors), 6, errors)

    def test_driver_imports_only_build_contract_and_private_target_adapter(self):
        from check_frontend_dependencies import check_stage1_headers

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            public = root / "src/include/ink/toolchain/driver/api.h"
            driver = root / "src/lib/toolchain/driver/target.cpp"
            backend = root / "src/lib/codegen/backend.cpp"
            adapter = root / "src/include/ink/llvm_target/triple.h"
            for path in (public, driver, backend, adapter):
                path.parent.mkdir(parents=True, exist_ok=True)
            public.write_text('#include "ink/inkmeta/build_types.h"\n')
            adapter.write_text('#include "ink/target/target_context.h"\n#include <llvm/TargetParser/Triple.h>\n')
            driver.write_text('#include "ink/llvm_target/triple.h"\n')
            backend.write_text('#include "ink/llvm_target/triple.h"\n')
            self.assertEqual(check_stage1_headers(root), [])

            public.write_text('#include "ink/inkmeta/container.h"\n#include "ink/llvm_target/triple.h"\n')
            driver.write_text('#include "../../target/llvm_triple.h"\n#include <llvm/IR/Module.h>\n')
            backend.write_text('#include "../target/llvm_triple.h"\n')
            adapter.write_text('#include <llvm/IR/Module.h>\n')
            errors = check_stage1_headers(root)
            self.assertEqual(sum("reverse header dependency" in error for error in errors), 2, errors)
            self.assertEqual(sum("private header" in error for error in errors), 2, errors)
            self.assertEqual(sum("forbidden LLVM header" in error for error in errors), 2, errors)

    def test_stage1_sema_implementation_dependencies_are_directional(self):
        from check_frontend_dependencies import stage1_imports

        self.assertIn("sema/check", stage1_imports("sema/driver", public=False))
        self.assertNotIn("sema/check", stage1_imports("sema/driver", public=True))
        for layer in ("sema/check", "sema/resolve", "sema/types", "sema/flow"):
            self.assertNotIn("sema/driver", stage1_imports(layer, public=False))
        self.assertIn("sema/expand", stage1_imports("sema/check", public=False))
        self.assertNotIn("sema/check", stage1_imports("sema/expand", public=False))

    def test_stage1_reverse_header_and_include_cycle(self):
        from check_frontend_dependencies import check_stage1_headers

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            hir = root / "src/include/ink/hir"
            hir.mkdir(parents=True)
            (hir / "a.h").write_text('#include "../sema/session/session.h"\n#include "b.h"\n')
            (hir / "b.h").write_text('#include "ink/hir/a.h"\n')
            errors = check_stage1_headers(root)
            self.assertTrue(any("reverse header" in e for e in errors), errors)
            self.assertTrue(any("cyclic header" in e for e in errors), errors)

    def test_stage1_driver_options_tools_and_submodule_cycles(self):
        from check_frontend_dependencies import check_stage1_headers

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            args_h = root / "src/include/ink/toolchain/driver/arguments.h"
            args_h.parent.mkdir(parents=True)
            args_h.write_text('#include "ink/sema/session/sema_session.h"\n')
            main_cpp = root / "src/tools/inkc/main.cpp"
            main_cpp.parent.mkdir(parents=True)
            main_cpp.write_text('#include "ink/hir/hir_module.h"\n#include <llvm/IR/Module.h>\n')
            expand_cpp = root / "src/lib/sema/expand/x.cpp"
            expand_cpp.parent.mkdir(parents=True)
            expand_cpp.write_text('#include "ink/sema/types/type_resolver.h"\n')
            types_cpp = root / "src/lib/sema/types/y.cpp"
            types_cpp.parent.mkdir(parents=True)
            types_cpp.write_text('#include "ink/sema/expand/attribute_resolver.h"\n')
            errors = check_stage1_headers(root)
            self.assertTrue(any("arguments.h" in e and "reverse header" in e for e in errors), errors)
            self.assertTrue(any("main.cpp" in e and "reverse header" in e for e in errors), errors)
            self.assertTrue(any("main.cpp" in e and "forbidden LLVM header" in e for e in errors), errors)
            self.assertTrue(any("cyclic submodule dependency" in e for e in errors), errors)

    def test_boundary_check_normalizes_headers_and_restricts_clang_private_access(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for mod in ("core", "frontend", "target"):
                (root / "src/include/ink" / mod).mkdir(parents=True)
                (root / "src/lib" / mod).mkdir(parents=True)
            (root / "src/include/ink/core/ok.h").write_text("int ok = 1;\n", encoding="utf-8")
            (root / "src/include/ink/target/ok.h").write_text("int ok = 1;\n", encoding="utf-8")
            (root / "src/lib/core/ok.cpp").write_text("int ok = 1;\n", encoding="utf-8")
            (root / "src/lib/target/ok.cpp").write_text("int ok = 1;\n", encoding="utf-8")
            (root / "src/include/ink/frontend/bad.h").write_text("constexpr unsigned X = 0xFFFF'FFFFU; void f() { ink::sema::leak(); }\n", encoding="utf-8")
            (root / "src/include/ink/core/bad_llvm.h").write_text('#include <llvm/ADT/StringRef.h>\n', encoding="utf-8")
            (root / "src/lib/frontend/ok.cpp").write_text("constexpr int N = 1'000 + 2'000;\n", encoding="utf-8")
            (root / "src/include/ink/frontend/tokenizer").mkdir(parents=True)
            (root / "src/include/ink/frontend/parser").mkdir(parents=True)
            (root / "src/include/ink/runtime").mkdir(parents=True)
            (root / "src/lib/runtime").mkdir(parents=True)
            (root / "src/include/ink/runtime/stub.h").write_text('#include "../core/support/trap_codes.def"\n', encoding="utf-8")
            (root / "src/lib/runtime/bad_rt.c").write_text('#include "ink/core/config.h"\n', encoding="utf-8")
            (root / "src/include/ink/frontend/parser/p.h").write_text("int p = 0;\n", encoding="utf-8")
            (root / "src/include/ink/frontend/tokenizer/bad_sub.h").write_text('#include "../parser/p.h"\n', encoding="utf-8")
            (root / "src/include/ink/frontend/tokenizer/bad_rel.h").write_text('#include "../../runtime/stub.h"\n', encoding="utf-8")
            (root / "src/include/ink/frontend/tokenizer/bad_path.h").write_text('#include "ink/frontend/tokenizer/../ast/ast_expr.h"\n#include <ink/frontend/..//sema/session.h>\n', encoding="utf-8")
            (root / "src/include/ink/frontend/tokenizer/bad_private.h").write_text('#include <UnicodeCharSets.h>\n', encoding="utf-8")
            (root / "src/lib/lexical").mkdir(parents=True)
            (root / "src/lib/lexical/unicode.cpp").write_text('#include <UnicodeCharSets.h>\n#include "clang/lib/Lex/Other.h"\n#include <Other.h>\n', encoding="utf-8")
            private = root / "src/third_party/llvm/clang/lib/Lex"
            private.mkdir(parents=True)
            (private / "Other.h").write_text("", encoding="utf-8")
            violations = check_source_boundaries(root)
            self.assertTrue(any("bad.h" in v for v in violations), violations)
            self.assertTrue(any("bad_llvm.h" in v and "LLVM/Clang" in v for v in violations), violations)
            self.assertTrue(any("bad_rt.c" in v and "reverse header" in v for v in violations), violations)
            self.assertFalse(any(v.startswith("src/include/ink/runtime/stub.h:") for v in violations), violations)
            self.assertTrue(any("bad_sub.h" in v for v in violations), violations)
            self.assertTrue(any("bad_rel.h" in v for v in violations), violations)
            self.assertTrue(any("bad_path.h" in v and "ast_expr.h" in v for v in violations), violations)
            self.assertTrue(any("bad_path.h" in v and "session.h" in v for v in violations), violations)
            self.assertTrue(any("bad_private.h" in v and "UnicodeCharSets.h" in v for v in violations), violations)
            self.assertEqual(sum("unicode.cpp" in v and "private Clang header" in v and "Other.h" in v for v in violations), 2, violations)
            self.assertFalse(any("unicode.cpp" in v and "UnicodeCharSets.h" in v for v in violations), violations)
            self.assertFalse(any("ok.cpp" in v for v in violations), violations)

    def test_stages_6_to_8_coverage_excluded_owners_and_build_info_json(self):
        from check_stage0_coverage import check_stage_manifest_assertions, check_unowned_rule_markers, read_build_target_flags, read_clang_import_flag, read_host_execution_flag, report_stage_manifest

        for stage, task, rule, diag in (
            (6, "6.4", "arch-linker-driver", "INK-D0011"),
            (7, "7.3", "arch-testing-harness", "INK-L0005"),
            (8, "8.5", "arch-ffigen-clang", "INK-L0011"),
        ):
            with self.subTest(stage=stage):
                owner = f"Stage{stage}Test.Owner"
                manifest = {owner: {"task": task, "rule": rule, "layer": "diagnostic", "diagnostics": [diag]}}
                rules = {rule}
                defined = {diag, "INK-L0099"}
                ok_run = parse_ctest_junit(BytesIO(f'<testsuite><testcase name="{owner}"><system-out>INK_CHECKED_DIAGNOSTIC {diag}</system-out></testcase></testsuite>'.encode()))
                self.assertFalse(check_stage_manifest_assertions(stage, manifest, {owner}, set(), {owner}, ok_run, defined, rules))
                wrong = {owner: {"task": task, "rule": rule, "layer": "diagnostic", "diagnostics": ["INK-L0099"]}}
                self.assertIn(f"UNCOVERED_STAGE{stage}_DIAGNOSTIC: INK-L0099 in {owner}", check_stage_manifest_assertions(stage, wrong, {owner}, set(), {owner}, ok_run, defined, rules))

                # Stage 6..8 conditionally excluded owner passes validation and reports as excluded.
                empty_run = parse_ctest_junit(BytesIO(b"<testsuite></testsuite>"))
                self.assertFalse(check_stage_manifest_assertions(stage, manifest, set(), {owner}, set(), empty_run, defined, rules))
                with redirect_stdout(StringIO()) as output:
                    report_stage_manifest(stage, manifest, empty_run, True, 1)
                self.assertIn("unverified (excluded by configuration)", output.getvalue())
                self.assertIn("1 excluded", output.getvalue())

        # Unowned rule markers are reported once globally rather than duplicated per stage.
        unowned = check_unowned_rule_markers({"Suite.Unmapped": "arch-testing-harness", "Suite.Owned": "arch-testing-harness"}, {"Suite.Owned"}, {"arch-testing-harness"})
        self.assertEqual(unowned, ["MISSING_STAGE_OWNER: Suite.Unmapped (arch-testing-harness)"])

        # Structured ink_test_build_info.json takes precedence over CMakeCache/CMakeSystem heuristics.
        with tempfile.TemporaryDirectory() as tmp:
            bdir = Path(tmp)
            (bdir / "ink_test_build_info.json").write_text('{"is_windows": false, "enable_assertions": false, "can_run_host": false, "enable_clang_import": true, "llvm_targets": ["AArch64"]}\n', encoding="utf-8")
            self.assertEqual(read_build_target_flags(bdir), (False, False, False))
            self.assertFalse(read_host_execution_flag(bdir))
            self.assertTrue(read_clang_import_flag(bdir))

    def test_declared_test_scanner_checks_comments_duplicates_and_assertion_guards(self):
        missing_comment = "TEST(Suite, NoComment) {}\n"
        _, _, errors = collect_declared_tests_from_text(missing_comment, "bad_test.cpp", True, True)
        self.assertTrue(any("missing descriptive comment" in e for e in errors), errors)

        dup_source = "// First.\nTEST(Suite, Dup) {}\n// Second.\nTEST(Suite, Dup) {}\n"
        _, _, dup_errors = collect_declared_tests_from_text(dup_source, "dup_test.cpp", True, True)
        self.assertTrue(any("duplicate declared" in e for e in dup_errors), dup_errors)

        assert_guarded = "#if INK_ENABLE_ASSERTIONS\n// Debug only.\nTEST(Suite, DebugOnly) {}\n#endif\n"
        dec_on, exc_on, err_on = collect_declared_tests_from_text(assert_guarded, "a_test.cpp", True, True)
        self.assertEqual(dec_on, {"Suite.DebugOnly"})
        self.assertEqual(exc_on, set())
        self.assertEqual(err_on, [])
        dec_off, exc_off, err_off = collect_declared_tests_from_text(assert_guarded, "a_test.cpp", True, False)
        self.assertEqual(dec_off, set())
        self.assertEqual(exc_off, {"Suite.DebugOnly"})
        self.assertEqual(err_off, [])

    def test_preproc_compound_conditions_and_lld_aarch64(self):
        from check_stage0_coverage import evaluate_preproc_condition, read_lld_flag, read_llvm_aarch64_flag

        self.assertTrue(evaluate_preproc_condition("defined(INK_TEST_LLD_ENABLED) && INK_TEST_LLD_ENABLED", True, True, has_lld=True))
        self.assertFalse(evaluate_preproc_condition("defined(INK_TEST_LLD_ENABLED) && INK_TEST_LLD_ENABLED", True, True, has_lld=False))
        self.assertTrue(evaluate_preproc_condition("INK_LLVM_HAS_AARCH64 || INK_LLVM_HAS_X86", True, True, has_llvm_x86=False, has_llvm_aarch64=True))
        self.assertFalse(evaluate_preproc_condition("INK_LLVM_HAS_AARCH64 && !defined(_WIN32)", True, True, has_llvm_aarch64=True))
        self.assertTrue(evaluate_preproc_condition("INK_LLVM_HAS_AARCH64 && !defined(_WIN32)", False, True, has_llvm_aarch64=True))

        with tempfile.TemporaryDirectory() as tmp:
            bdir = Path(tmp)
            (bdir / "ink_test_build_info.json").write_text('{"enable_lld": true, "llvm_targets": ["X86", "AArch64"]}\n', encoding="utf-8")
            self.assertTrue(read_lld_flag(bdir))
            self.assertTrue(read_llvm_aarch64_flag(bdir))


if __name__ == "__main__":
    unittest.main()
