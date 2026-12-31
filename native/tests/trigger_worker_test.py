"""触发器兼容进程的离线验证。填入模拟管道，所有 DNS、HTTP 和系统调用均用替身。"""
from contextlib import ExitStack
import io
import json
import os
from pathlib import Path
import runpy
import socket
import subprocess
import sys
import threading
import unittest
from unittest.mock import Mock, call, patch


ROOT = Path(__file__).resolve().parents[2]
SOURCES = {
    name: (ROOT / "native" / "automation" / (name + ".py")).read_text(encoding="utf-8")
    for name in ("trigger_actions", "trigger_safe")
}
WORKER = ROOT / "native" / "automation" / "trigger_worker.py"


def event(**rule):
    return {"name": "样例 1", "direction": "RX", "hits": 3, "rule": rule}


def addresses(*hosts):
    return [(socket.AF_INET, socket.SOCK_STREAM, 0, "", (host, 443)) for host in hosts]


class TriggerWorkerTest(unittest.TestCase):
    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        stack.enter_context(patch.dict(sys.modules))
        self.worker = runpy.run_path(str(WORKER))
        self.runner = self.worker["load_sources"](SOURCES)
        self.actions = sys.modules["automation.trigger_actions"]
        self.exec = stack.enter_context(patch.object(subprocess, "Popen"))
        self.child = self.exec.return_value
        self.child.pid = None
        self.child.poll.return_value = None
        self.kill = stack.enter_context(patch.object(subprocess, "run"))
        self.killpg = stack.enter_context(patch.object(os, "killpg", create=True))
        self.lookup = stack.enter_context(patch.object(socket, "getaddrinfo"))
        self.network = stack.enter_context(patch.object(socket, "create_connection",
                                                        side_effect=AssertionError("actual network")))
        self.http = stack.enter_context(patch.object(self.actions, "_PinnedHTTPConnection"))
        self.https = stack.enter_context(patch.object(self.actions, "_PinnedHTTPSConnection"))
        self.threads = stack.enter_context(patch.object(threading, "Thread"))
        self.threads.side_effect = lambda target, daemon: Mock(start=target)

    def tearDown(self):
        self.runner.stop_procs()
        self.network.assert_not_called()
        self.kill.assert_not_called()
        self.killpg.assert_not_called()

    def test_protocol_and_shutdown(self):
        """消费真实资源加载协议，null 后面的事件不能继续触发。"""
        records = [SOURCES, event(), event(run_cmd_on=True, run_cmd="mock {hits}"), None,
                   event(run_cmd_on=True, run_cmd="after")]
        raw = io.BytesIO(b"".join(json.dumps(row).encode() + b"\n" for row in records))
        status = io.StringIO()
        with patch.object(os, "dup", return_value=10), patch.object(os, "dup2"), \
                patch.object(os, "fdopen", side_effect=[raw, status]), \
                patch.dict(self.worker["main"].__globals__, load_sources=Mock(return_value=self.runner)):
            self.worker["main"]()
        self.assertEqual(status.getvalue(), "0\n0\n")
        self.exec.assert_called_once()
        self.assertTrue(self.runner.stopping)
        self.assertEqual(self.runner.busy, 0)

    def test_disabled_commands_and_placeholders(self):
        self.runner.on_trigger_hit(event(run_cmd="not-authorized", webhook_url="https://example.invalid"))
        self.exec.assert_not_called()
        self.lookup.assert_not_called()
        self.runner.on_trigger_hit(event(run_cmd_on=True, run_cmd="mock {name} {hits} {dir} {pattern}",
                                         pattern="A\n B"))
        self.exec.assert_called_once()
        quoted = '"样例 1" "3" "RX" "A B"' if sys.platform == "win32" else "'样例 1' 3 RX 'A B'"
        self.assertEqual(self.exec.call_args.args, ("mock " + quoted,))
        self.child.wait.assert_called_once_with(timeout=30.0)
        self.assertFalse(self.runner.procs)

    def test_timeout_releases_slot(self):
        self.child.wait.side_effect = [subprocess.TimeoutExpired("mock", 30), 0]
        self.runner.on_trigger_hit(event(run_cmd_on=True, run_cmd="mock"))
        self.assertEqual(self.child.wait.call_args_list, [call(timeout=30.0), call(timeout=2)])
        self.child.terminate.assert_called_once()
        self.assertEqual((self.runner.busy, self.runner.launching), (0, 0))
        self.assertFalse(self.runner.procs)

    def test_shared_limit_and_cancel_queued_commands(self):
        jobs = []
        self.threads.side_effect = lambda target, daemon: Mock(start=lambda: jobs.append(target))
        for _ in range(10):
            self.runner.on_trigger_hit(event(run_cmd_on=True, run_cmd="mock"))
        self.runner.on_trigger_hit(event(webhook=True, webhook_url="https://example.invalid"))
        self.assertEqual(len(jobs), 8)
        self.assertEqual(self.runner.busy, 8)
        self.assertEqual(self.runner.dropped_actions(), 3)
        self.runner.stop_procs()
        for job in jobs:
            job()
        self.runner.on_trigger_hit(event(run_cmd_on=True, run_cmd="after"))
        self.exec.assert_not_called()
        self.assertEqual(self.runner.busy, 0)

    def test_stop_active_command_and_launch_race(self):
        self.runner.procs.add(self.child)
        self.runner.stop_procs()
        self.child.terminate.assert_called_once()
        self.assertFalse(self.runner.procs)
        self.runner = self.actions.TriggerActionRunner()

        def launch(*args, **kwargs):
            self.runner.stopping = True
            return self.child

        self.exec.side_effect = launch
        self.runner.on_trigger_hit(event(run_cmd_on=True, run_cmd="mock"))
        self.assertEqual(self.child.terminate.call_count, 2)
        self.assertFalse(self.runner.procs)
        self.assertEqual(self.runner.launching, 0)

    def test_http_and_mixed_dns_are_rejected(self):
        self.runner.on_trigger_hit(event(webhook=True, webhook_url="http://example.invalid/"))
        self.lookup.assert_not_called()
        self.lookup.return_value = addresses("1.1.1.1", "127.0.0.1")
        self.runner.on_trigger_hit(event(webhook=True, webhook_url="https://example.invalid/"))
        self.lookup.assert_called_once_with("example.invalid", 443, type=socket.SOCK_STREAM)
        self.lookup.side_effect = OSError("mock DNS failed")
        self.runner.on_trigger_hit(event(webhook=True, webhook_url="https://example.invalid/"))
        self.http.assert_not_called()
        self.https.assert_not_called()
        self.assertEqual(self.runner.busy, 0)

    def test_pinned_post_and_no_redirects(self):
        self.lookup.return_value = addresses("1.1.1.1")
        connection = self.https.return_value
        response = connection.getresponse.return_value
        response.status = 302
        self.runner.on_trigger_hit(event(webhook=True, webhook_url="https://example.invalid/event?q=1#skip",
                                         pattern="hi"))
        self.https.assert_called_once_with("example.invalid", 443, "1.1.1.1", timeout=5)
        connection.request.assert_called_once()
        self.assertEqual(connection.request.call_args.args, ("POST", "/event?q=1"))
        payload = json.loads(connection.request.call_args.kwargs["body"])
        self.assertEqual((payload["name"], payload["direction"], payload["hits"], payload["pattern"]),
                         ("样例 1", "RX", 3, "hi"))
        response.read.assert_called_once_with(256)
        connection.close.assert_called_once()
        self.assertFalse(self.actions._post_webhook("https://example.invalid/", b"{}"))
        self.lookup.return_value = addresses("127.0.0.1")
        self.http.return_value.getresponse.return_value.status = 200
        self.assertTrue(self.actions._post_webhook("http://example.invalid/", b"{}", allow_insecure=True))
        self.http.assert_called_once_with("example.invalid", 80, "127.0.0.1", timeout=5)


if __name__ == "__main__":
    unittest.main()
