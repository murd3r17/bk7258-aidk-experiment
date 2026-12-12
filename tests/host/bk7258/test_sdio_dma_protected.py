#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Safety acceptance against the pinned SDK and BK7258 team commit.

These acceptance tests can run against the fixed baseline or a candidate. IRQ injection
carries only raw/mask/pending state. The SDK is read from a disposable
reference directory. The default baseline reads only the pinned Git object.
"""

import argparse
import hashlib
import os
import shutil
from pathlib import Path
import subprocess
import tempfile
import unittest

TEAM_REV = "e34ee013e2fdfc57cab9cce63da01aa631c2fce8"
SDK_DRIVER = "ap/middleware/driver/sdio_host/sdio_host_driver.c"
LOWER = "chips/bk7258/ap/bk7258_sdio.c"
MOCK = Path(__file__).with_name("sdio_tx_safety_mock.c")


def function(source, signature, after=0):
    start = source.index(signature, after)
    end = source.index("\n}\n", source.index("\n{", start))
    return source[start:end + 3]


def team_file(team, team_source):
    if team_source is None:
        if team is None:
            raise ValueError("baseline mode requires --team")
        repo = team.resolve()
        data = subprocess.check_output(
            ["git", "-C", str(repo), "show", f"{TEAM_REV}:{LOWER}"]
        )
        location = f"{repo} Git object {TEAM_REV}:{LOWER}"
        mode = "baseline"
    else:
        path = team_source.resolve()
        if path.is_dir():
            path = path / LOWER
        data = path.read_bytes()
        repo = path.parent
        location = str(path)
        mode = "candidate"

    head = subprocess.run(
        ["git", "-C", str(repo), "rev-parse", "--verify", "HEAD"],
        capture_output=True, text=True,
    )
    checkout = head.stdout.strip() if head.returncode == 0 else "unavailable"
    print(f"team_source={mode} path={location}", flush=True)
    print(f"team_HEAD={checkout} source_sha256={hashlib.sha256(data).hexdigest()}",
          flush=True)
    return data.decode("utf-8").replace("\r\n", "\n")


def compile_mock(work, sdk, lower, cc, sdk_spe):
    # Keep the actual ISR dispatch, DMA finish and write wait functions.
    # The hardware boundary is a deterministic mock. The width adaptation
    # only avoids truncating the host pointer in the original 32-bit cast.
    v2 = sdk.index("#if (CONFIG_SDIO_V2P0)\nstatic void sdio_host_isr(void)")
    (work / "sdk_isr.inc").write_text(
        function(sdk, "static void sdio_host_isr(void)", v2), encoding="utf-8"
    )
    irq_barrier = "bk_err_t bk_sdio_host_tx_barrier(void)" in sdk
    block_response = "enum sdio_tx_response_state {" in sdk
    checked_command = "enum sdio_checked_cmd_state {" in sdk
    if checked_command:
        begin = sdk.index("static uint32_t s_sdio_cmd_index = 0;")
        end = sdk.index("uint32_t bk_sdio_host_get_cmd_rsp_argument(", begin)
        (work / "sdk_command.inc").write_text(sdk[begin:end], encoding="utf8")
    start = ""
    if block_response:
        first = sdk.rindex("#if CONFIG_SDIO_V2P0", 0, sdk.index("enum sdio_tx_response_state"))
        last = sdk.index("\n#if CONFIG_SDIO_GDMA_EN\n#if CONFIG_SDIO_V2P0", first)
        (work / "sdk_response.inc").write_text(sdk[first:last], encoding="utf8")
        (work / "sdk_cpu.inc").write_text(
            function(sdk, "static bk_err_t sdio_host_cpu_write_fifo("), encoding="utf8")

    if irq_barrier:
        a = sdk.index("/* V2/GDMA TX is owned by AP logical CPU0.")
        b = sdk.index("\n#endif", sdk.index("bk_err_t bk_sdio_host_tx_barrier(", a))
        start = sdk[a:b] + "\n" + function(sdk, "static bk_err_t sdio_dma_tx_start(")
    (work / "sdk_dma.inc").write_text(
        start + function(sdk, "void sdio_dma_tx_finish(")
        + function(sdk, "static bk_err_t sdio_dma_write_fifo(").replace(
            "(uint32_t)write_data", "(uintptr_t)write_data"
        ), encoding="utf-8",
    )
    sendsetup = lower.rindex("static int bk7258_sdio_sendsetup(")
    sram = "static uint32_t g_sdio_tx_sram[8192 / sizeof(uint32_t)];"
    assert sram in lower
    code = sram + "\n" + function(lower, "static int bk7258_sdio_map_err(") + "\n"
    candidate_guard = "#ifdef CONFIG_SDIO_GDMA_EN\n\n/* BK7258 GDMA dma_struct.h"
    if candidate_guard in lower:
        first = lower.index(candidate_guard)
        last = lower.index("#endif /* CONFIG_SDIO_GDMA_EN */", first)
        last += len("#endif /* CONFIG_SDIO_GDMA_EN */")
        code += lower[first:last] + "\n"
        gates = []
        for signature in (
            "static void bk7258_sdio_reset(",
            "static void bk7258_sdio_widebus(",
            "static void bk7258_sdio_clock(",
            "static void bk7258_sdio_blocksetup(",
            "static int bk7258_sdio_sendcmd(",
            "static int bk7258_sdio_recvsetup(",
            "static int bk7258_sdio_cancel(",
            "int bk7258_sdio_initialize(",
        ):
            gates.append(function(lower, signature, lower.rindex(signature)))
        (work / "gates.inc").write_text("".join(gates), encoding="utf8")
    code += function(lower, "static int bk7258_sdio_finish_single_transfer(")
    if candidate_guard in lower:
        code += function(lower, "static int bk7258_sdio_sendsetup_locked(")
    code += function(lower, "static int bk7258_sdio_sendsetup(", sendsetup)
    if block_response:
        signature = "static sdio_eventset_t bk7258_sdio_eventwait("
        code += function(lower, signature, lower.rindex(signature))
    if checked_command:
        code += function(lower, "static int bk7258_sdio_sendcmd_locked(")
    (work / "lower.inc").write_text(code, encoding="utf8")
    features = ["-DHAS_TX_QUARANTINE"] if candidate_guard in lower else []
    if irq_barrier:
        features.extend(["-DHAS_TX_IRQ_BARRIER", f"-DCONFIG_SPE={sdk_spe}"])
    if block_response:
        features.append("-DHAS_BLOCK_RESPONSE")
    if checked_command:
        features.append("-DHAS_CHECKED_COMMAND")
    exe = work / ("sdio-tx.exe" if os.name == "nt" else "sdio-tx")
    subprocess.run(
        [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-pthread", *features,
         "-I", str(work), str(MOCK), "-o", str(exe)],
        check=True,
    )
    return exe


BLOCK_TESTS = (
    "test_fifo_empty_without_current_data_wr_end_not_success",
    "test_current_data_wr_end_status_6_rejected",
    "test_current_data_wr_end_status_2_accepted",
    "test_stale_data_wr_end_status_2_not_current",
    "test_data_wr_end_late_within_deadline",
    "test_data_wr_end_timeout",
    "test_data_wr_end_before_dma_callback",
    "test_dma_before_data_wr_end",
    "test_multiple_shared_irq_sources_with_data_wr_end",
    "test_duplicate_data_wr_end_not_double_posted",
    "test_first_block_error_not_overwritten",
    "test_cmd12_failure_still_faults_after_valid_block_response",
    "test_unqualified_write_end_while_dma_active_not_success",
    "test_card_rejection_is_not_success",
)


class TxSafety(unittest.TestCase):
    binary = None
    irq_overlay = False
    block_response = False
    checked_command = False

    def check_case(self, name):
        if name.startswith(("irq-", "cmd12-", "shared-", "sram-")) and not self.irq_overlay:
            self.skipTest("requires the phase B SDK overlay")
        if name.startswith("block-") and not self.block_response:
            self.skipTest("requires the C1 SDK overlay")
        if name.startswith("checked-") and not self.checked_command:
            self.skipTest("requires the C2-A SDK overlay")
        result = subprocess.run([str(self.binary), name], text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=15)
        print(result.stdout, end="", flush=True)
        self.assertEqual(result.returncode, 0, result.stdout)

    def test_shared_sram_snapshot_bounds(self):
        self.check_case("sram-bounds")

    def test_stale_irq_after_next_generation_arm(self):
        self.check_case("stale-irq")

    def test_irq_arrives_before_mask(self):
        self.check_case("irq-before-mask")

    def test_irq_arrives_during_stop(self):
        self.check_case("irq-during-stop")

    def test_irq_arrives_after_dma_inactive(self):
        self.check_case("irq-after-inactive")

    def test_irq_inflight_before_post_rejects_recovery(self):
        self.check_case("irq-inflight")

    def test_irq_existing_token_is_drained(self):
        self.check_case("irq-old-token")

    def test_irq_between_pending_clear_and_arm(self):
        self.check_case("irq-arm-window")

    def test_irq_recovery_failure_blocks_new_tx(self):
        self.check_case("irq-recovery-fail")

    def test_irq_route_mismatch_blocks_new_tx(self):
        self.check_case("irq-wrong-route")

    def test_irq_single_write_recovery_releases_lower_half(self):
        self.check_case("irq-lower-recovered")

    def test_irq_lower_half_failure_stays_faulted(self):
        self.check_case("irq-lower-faulted")

    def test_irq_dma_route_on_wrong_core_rejects_recovery(self):
        self.check_case("irq-wrong-dma-route")

    def test_irq_dma_bank_one_recovers(self):
        self.check_case("irq-lower-bank-one")

    def test_irq_unrelated_rx_event_is_preserved(self):
        self.check_case("irq-rx-pending")

    def test_shared_rx_edge_before_pending_clear(self):
        self.check_case("shared-rx-edge")

    def test_shared_command_edge_before_pending_clear(self):
        self.check_case("shared-cmd-edge")

    def test_shared_error_edge_before_pending_clear(self):
        self.check_case("shared-timeout-edge")

    def test_shared_rx_level_repends(self):
        self.check_case("shared-rx-level")

    def test_shared_simultaneous_sources_are_dispatched(self):
        self.check_case("shared-coalesced")

    def test_shared_stale_tx_and_rx_dispatch(self):
        self.check_case("shared-old-tx-rx")

    def test_shared_event_after_former_clear_point_dispatches(self):
        self.check_case("shared-late-arm")

    def test_shared_raw_without_pending_refuses_arm(self):
        self.check_case("shared-no-delivery")

    def test_shared_refusal_then_sdk_retry(self):
        self.check_case("shared-retry")

    def test_shared_rx_crc_error_is_notified_once(self):
        self.check_case("shared-rx-crc")

    def test_shared_rx_dispatch_after_tx_recovery(self):
        self.check_case("shared-post-recovery")

    def test_dma_stop_failure_blocks_next_tx(self):
        self.check_case("stop-disable-fail")

    def test_dma_stop_success_but_active_blocks_next_tx(self):
        self.check_case("stop-ok-still-active")

    def test_dma_stop_failure_alone_blocks_next_tx(self):
        self.check_case("stop-only")

    def test_dma_disable_failure_alone_blocks_next_tx(self):
        self.check_case("disable-only")

    def test_dma_status_read_failure_blocks_next_tx(self):
        self.check_case("status-read-fail")

    def test_dma_cmd12_failure_preserves_first_error(self):
        self.check_case("cmd12-failure")

    def test_dma_active_after_sdk_success_blocks_next_tx(self):
        self.check_case("false-sdk-success")

    def test_dma_finish_pending_after_stop_blocks_next_tx(self):
        self.check_case("finish-pending")

    def test_dma_finish_mask_stuck_after_stop_blocks_next_tx(self):
        self.check_case("finish-mask-stuck")

    def test_dma_quiet_timeout_still_blocks_without_recovery(self):
        self.check_case("quiet-timeout")

    def test_dma_finish_pending_before_arm_rejects_without_copy(self):
        self.check_case("pending-before-arm")

    def test_dma_wrong_owner_before_arm_rejects_without_copy(self):
        self.check_case("wrong-owner-before-arm")

    def test_dma_enable_failure_rejects_without_copy(self):
        self.check_case("enable-failure")

    def test_dma_concurrent_tx_preserves_current_owner(self):
        self.check_case("concurrent")

    def test_cmd12_timeout_blocks_next_tx(self):
        self.check_case("cmd12-send-timeout")

    def test_cmd12_response_timeout_blocks_next_tx(self):
        self.check_case("cmd12-response-timeout")

    def test_cmd12_r1_error_blocks_next_tx(self):
        self.check_case("cmd12-bad-r1")

    def test_cmd12_failure_preserves_first_data_error(self):
        self.check_case("cmd12-first-data-error")

    def test_cmd12_success_allows_next_tx(self):
        self.check_case("cmd12-success")

    def test_cmd12_failure_blocks_reset_and_reinit_bypass(self):
        self.check_case("cmd12-bypass")

    def test_cmd12_failure_preserves_sram(self):
        self.check_case("cmd12-sram")

    def test_cmd12_failure_blocks_dma_arm(self):
        self.check_case("cmd12-dma-arm")

    def test_fifo_empty_without_current_data_wr_end_not_success(self):
        self.check_case("block-fifo-only")

    def test_current_data_wr_end_status_6_rejected(self):
        self.check_case("block-rejected")

    def test_current_data_wr_end_status_2_accepted(self):
        self.check_case("block-accepted")

    def test_stale_data_wr_end_status_2_not_current(self):
        self.check_case("block-stale")

    def test_data_wr_end_late_within_deadline(self):
        self.check_case("block-late")

    def test_data_wr_end_timeout(self):
        self.check_case("block-timeout")

    def test_data_wr_end_before_dma_callback(self):
        self.check_case("block-before-callback")

    def test_dma_before_data_wr_end(self):
        self.check_case("block-after-dma")

    def test_multiple_shared_irq_sources_with_data_wr_end(self):
        self.check_case("block-shared")

    def test_duplicate_data_wr_end_not_double_posted(self):
        self.check_case("block-duplicate")

    def test_first_block_error_not_overwritten(self):
        self.check_case("block-cpu-first")

    def test_cmd12_failure_still_faults_after_valid_block_response(self):
        self.check_case("block-cmd12")

    def test_unqualified_write_end_while_dma_active_not_success(self):
        self.check_case("block-ambiguous")

    def test_card_rejection_is_not_success(self):
        self.check_case("reject-card-status")

    def test_checked_cmd_cmd12_normal(self):
        self.check_case("checked-12-normal")

    def test_checked_cmd_cmd12_send_failure(self):
        self.check_case("checked-12-send-fail")

    def test_checked_cmd_cmd12_timeout(self):
        self.check_case("checked-12-timeout")

    def test_checked_cmd_cmd12_r1_error(self):
        self.check_case("checked-12-r1-error")

    def test_checked_cmd_cmd13_normal(self):
        self.check_case("checked-13-normal")

    def test_checked_cmd_cmd13_late_before_deadline(self):
        self.check_case("checked-13-late")

    def test_checked_cmd_cmd13_same_index_old(self):
        self.check_case("checked-13-old")

    def test_checked_cmd_cmd13_index_mismatch(self):
        self.check_case("checked-13-index")

    def test_checked_cmd_cmd13_crc_error(self):
        self.check_case("checked-13-crc")

    def test_checked_cmd_shared_rx(self):
        self.check_case("checked-13-rx")

    def test_checked_cmd_shared_tx(self):
        self.check_case("checked-13-tx")

    def test_checked_cmd_old_queue(self):
        self.check_case("checked-13-old-queue")

    def test_checked_cmd_full_queue(self):
        self.check_case("checked-13-full")

    def test_checked_cmd_late_after_timeout(self):
        self.check_case("checked-13-after-timeout")

    def test_checked_cmd_unsolicited_same_index_after_success(self):
        self.check_case("checked-13-after-success")

    def test_checked_cmd_wrong_response_type(self):
        self.check_case("checked-13-norsp")

    def test_checked_cmd_duplicate_response(self):
        self.check_case("checked-13-duplicate")

    def test_checked_cmd_controller_type_changed(self):
        self.check_case("checked-13-long")

    def test_checked_cmd_hardware_timeout(self):
        self.check_case("checked-13-hw-timeout")

    def test_checked_cmd_pre_send_recheck(self):
        self.check_case("checked-13-config-window")

    def test_control_fresh_completion(self):
        self.check_case("fresh-irq")

    def test_control_hardware_inactive_permits_new_tx(self):
        self.check_case("hardware-recovered")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--team", type=Path, help="baseline: read the fixed Git object")
    source.add_argument("--team-source", type=Path,
                        help="candidate: read a source tree or bk7258_sdio.c")
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--sdk-overlay", type=Path,
                        help="apply a candidate SDK patch in a temporary copy")
    parser.add_argument("--irq-only", action="store_true",
                        help="run the T1 boundary cases and normal IRQ control")
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    parser.add_argument("--sdk-spe", choices=(0, 1), type=int, default=1,
                        help="model the SDK's secure (default) or nonsecure IRQ sources")
    parser.add_argument("--dma-only", action="store_true",
                        help="run the 16 DMA safety regressions")
    parser.add_argument("--cmd12-only", action="store_true",
                        help="run the CMD12 shutdown and TX admission cases")
    parser.add_argument("--shared-only", action="store_true",
                        help="run the shared SDIO IRQ dispatch cases")
    parser.add_argument("--block-only", action="store_true",
                        help="run C1 block-response tests including the original T4")
    parser.add_argument("--command-only", action="store_true",
                        help="run checked CMD12/CMD13 response ownership")
    parser.add_argument("tests", nargs="*", help="optional individual test names")
    args = parser.parse_args()
    sdk_file = (args.sdk / SDK_DRIVER).resolve()
    sdk_data = sdk_file.read_bytes()
    print(f"sdk_path={sdk_file} sha256={hashlib.sha256(sdk_data).hexdigest()}",
          flush=True)
    sdk = sdk_data.decode("utf-8").replace("\r\n", "\n")
    lower = team_file(args.team, args.team_source)
    if "int bk7258_sdio_tx_irq_route(" in lower and not args.sdk_overlay:
        parser.error("the phase B candidate requires --sdk-overlay")
    with tempfile.TemporaryDirectory(prefix="bk7258-tx-safety-") as tmp:
        work = Path(tmp)
        if args.sdk_overlay:
            overlay = args.sdk_overlay.resolve()
            copy = work / "sdk" / SDK_DRIVER
            copy.parent.mkdir(parents=True)
            shutil.copyfile(sdk_file, copy)
            subprocess.run(["git", "init", "-q"], cwd=work / "sdk", check=True)
            for check in (["--check"], []):
                subprocess.run(["git", "apply", *check, str(overlay)],
                               cwd=work / "sdk", check=True)
            data = copy.read_bytes()
            if data == sdk_data or b"bk_sdio_host_tx_barrier(void)" not in data:
                parser.error("the SDK overlay did not install the TX barrier")
            print(f"sdk_overlay={overlay} patched_sha256={hashlib.sha256(data).hexdigest()}",
                  flush=True)
            sdk = data.decode("utf8").replace("\r\n", "\n")
        TxSafety.irq_overlay = "bk_err_t bk_sdio_host_tx_barrier(void)" in sdk
        TxSafety.block_response = "enum sdio_tx_response_state" in sdk
        TxSafety.checked_command = "enum sdio_checked_cmd_state {" in sdk
        TxSafety.binary = compile_mock(work, sdk, lower, args.cc, args.sdk_spe)
        loader = unittest.TestLoader()
        if args.tests:
            suite = loader.loadTestsFromNames(
                [f"TxSafety.{name}" for name in args.tests], module=__import__(__name__)
            )
        elif args.irq_only:
            suite = unittest.TestSuite(TxSafety(name)
                                      for name in loader.getTestCaseNames(TxSafety)
                                      if name.startswith("test_irq_") or name in {
                                          "test_stale_irq_after_next_generation_arm",
                                          "test_control_fresh_completion"})
        elif args.command_only:
            if "enum sdio_checked_cmd_state {" not in sdk:
                parser.error("--command-only requires the C2-A SDK overlay")
            suite = unittest.TestSuite(TxSafety(name) for name in
                                       loader.getTestCaseNames(TxSafety)
                                       if name.startswith("test_checked_cmd_"))
        elif args.block_only:
            if not TxSafety.block_response:
                parser.error("--block-only requires the C1 SDK overlay")
            suite = unittest.TestSuite(TxSafety(method) for method in BLOCK_TESTS)
        elif args.shared_only:
            suite = unittest.TestSuite(TxSafety(name)
                                      for name in loader.getTestCaseNames(TxSafety)
                                      if name.startswith("test_shared_"))
        elif args.cmd12_only:
            suite = unittest.TestSuite(TxSafety(name)
                                      for name in loader.getTestCaseNames(TxSafety)
                                      if name.startswith("test_cmd12_"))
        elif args.dma_only:
            outside = {"test_stale_irq_after_next_generation_arm", *BLOCK_TESTS}
            suite = unittest.TestSuite(TxSafety(name)
                                      for name in loader.getTestCaseNames(TxSafety)
                                      if not name.startswith(("test_irq_", "test_cmd12_", "test_shared_", "test_checked_cmd_"))
                                      and name not in outside)
        else:
            suite = loader.loadTestsFromTestCase(TxSafety)
        result = unittest.TextTestRunner(verbosity=2).run(suite)
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    raise SystemExit(main())
