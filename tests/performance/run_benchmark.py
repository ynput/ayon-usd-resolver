#!/usr/bin/env python3
"""Run the standalone resolver benchmark against one or two builds.

The runner deliberately uses only the Python standard library. It can start a
small AYON-compatible HTTP server for deterministic runs, or use a real AYON
server supplied through the normal environment variables. Each case runs in a
fresh benchmark process so resolver globals and caches cannot leak between
phases or builds.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import socket
import statistics
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any


class MockState:
    def __init__(self, latency_ms: float) -> None:
        self.latency_ms = latency_ms
        self.lock = threading.Lock()
        self.requests = 0
        self.resolved_uris = 0

    def record(self, uri_count: int) -> None:
        with self.lock:
            self.requests += 1
            self.resolved_uris += uri_count

    def snapshot(self) -> tuple[int, int]:
        with self.lock:
            return self.requests, self.resolved_uris


class MockAyonHandler(BaseHTTPRequestHandler):
    server: MockAyonServer
    protocol_version = "HTTP/1.1"

    def setup(self) -> None:
        super().setup()
        self.connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    def log_message(self, _format: str, *_args: object) -> None:
        return

    def _delay(self) -> None:
        if self.server.state.latency_ms > 0:
            time.sleep(self.server.state.latency_ms / 1000.0)

    def _send_json(self, status: int, payload: object) -> None:
        body = json.dumps(payload, separators=(",", ":")).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self) -> None:  # noqa: N802 - required by BaseHTTPRequestHandler
        self._delay()
        if self.path in {"/api/info", "/api/users/me"}:
            self._send_json(200, {})
            return
        if (
            self.path.startswith("/api/projects/")
            and "/siteRoots" in self.path
        ):
            self._send_json(200, {"work": "/show/bench"})
            return
        self._send_json(404, {"detail": "not found"})

    def do_POST(self) -> None:  # noqa: N802 - required by BaseHTTPRequestHandler
        self._delay()
        length = int(self.headers.get("Content-Length", "0"))
        try:
            payload = json.loads(self.rfile.read(length))
        except json.JSONDecodeError as exc:
            self._send_json(400, {"detail": str(exc)})
            return
        if not isinstance(payload, dict) or not isinstance(
            payload.get("uris", []), list
        ):
            self._send_json(400, {"detail": "uris must be a list"})
            return
        uris = payload["uris"]

        response = []
        for uri in uris:
            uri_text = str(uri)
            digest = hashlib.sha256(uri_text.encode("utf-8")).hexdigest()[:20]
            response.append(
                {
                    "uri": uri_text,
                    "entities": [
                        {"filePath": f"/show/bench/assets/{digest}.usd"}
                    ],
                }
            )
        self.server.state.record(len(response))
        self._send_json(200, response)


class MockAyonServer(ThreadingHTTPServer):
    def __init__(self, latency_ms: float) -> None:
        super().__init__(("127.0.0.1", 0), MockAyonHandler)
        self.state = MockState(latency_ms)

    @property
    def url(self) -> str:
        return f"http://127.0.0.1:{self.server_address[1]}"


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--candidate",
        type=Path,
        required=True,
        help="benchmark binary for the new build",
    )
    parser.add_argument(
        "--baseline", type=Path, help="benchmark binary for the previous build"
    )
    parser.add_argument(
        "--scenario",
        choices=("all", "mapping", "resolver", "api"),
        default="all",
    )
    parser.add_argument(
        "--phases",
        nargs="+",
        choices=("cold", "warm", "stream", "mixed"),
        default=("cold", "warm", "stream", "mixed"),
    )
    parser.add_argument(
        "--api-modes",
        nargs="+",
        choices=("serial", "batch"),
        default=("serial", "batch"),
    )
    parser.add_argument("--operations", type=int, default=20_000)
    parser.add_argument("--unique-uris", type=int, default=2_000)
    parser.add_argument("--hotset", type=int, default=128)
    parser.add_argument("--mapping-count", type=int, default=10_000)
    parser.add_argument("--warmup", type=int, default=1_000)
    parser.add_argument("--threads", type=int, default=1)
    parser.add_argument("--seed", type=int, default=42)
    parser.add_argument(
        "--no-sdf-args",
        action="store_true",
        help="omit SDF format arguments from generated resolver traffic",
    )
    parser.add_argument(
        "--uri-file", type=Path, help="newline-delimited production URI corpus"
    )
    parser.add_argument(
        "--latency-ms",
        type=float,
        default=20.0,
        help="per-request latency for the local AYON-compatible server",
    )
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument(
        "--timeout",
        type=float,
        default=900.0,
        help="per-process timeout in seconds (default: 900)",
    )
    parser.add_argument(
        "--live-server",
        action="store_true",
        help="use AYON_* environment variables instead of a mock",
    )
    parser.add_argument(
        "--output",
        type=Path,
        help="write the complete JSON report to this path",
    )
    return parser.parse_args()


def benchmark_arguments(
    args: argparse.Namespace, case: dict[str, str]
) -> list[str]:
    command = [
        "--scenario",
        case["scenario"],
        "--operations",
        str(args.operations),
        "--unique-uris",
        str(args.unique_uris),
        "--hotset",
        str(args.hotset),
        "--mapping-count",
        str(args.mapping_count),
        "--warmup",
        str(args.warmup),
        "--threads",
        str(args.threads),
        "--seed",
        str(args.seed),
    ]
    if case.get("phase"):
        command.extend(("--phase", case["phase"]))
    if case.get("api_mode"):
        command.extend(("--api-mode", case["api_mode"]))
    if args.uri_file:
        command.extend(("--uri-file", str(args.uri_file)))
    if args.no_sdf_args:
        command.append("--no-sdf-args")
    return command


def extract_json(stdout: str) -> dict[str, Any]:
    for raw_line in reversed(stdout.splitlines()):
        line = raw_line.strip()
        if not line.startswith("{"):
            continue
        try:
            result = json.loads(line)
        except json.JSONDecodeError:
            continue
        if "scenario" in result and "wall_ms" in result:
            return result
    message = "benchmark did not emit a metrics JSON line"
    raise RuntimeError(message)


def run_one(
    binary: Path,
    args: argparse.Namespace,
    case: dict[str, str],
) -> dict[str, Any]:
    environment = os.environ.copy()
    environment.setdefault("AYON_USD_RESOLVER_LOG_LVL", "error")
    if not args.live_server:
        environment.setdefault("AYON_API_KEY", "standalone-benchmark")
        environment.setdefault("AYON_PROJECT_NAME", "bench")
        environment.setdefault("AYON_SITE_ID", "standalone-benchmark-site")
    if case["scenario"] != "mapping":
        environment["AYON_USD_RESOLVER_ENABLE_PINNING"] = "false"
        environment.pop("AYON_USD_RESOLVER_PINNING_FILE", None)
        environment.pop("AYON_USD_RESOLVER_PINNING_ROOTS", None)

    server: MockAyonServer | None = None
    server_thread: threading.Thread | None = None
    if case["scenario"] != "mapping" and not args.live_server:
        server = MockAyonServer(args.latency_ms)
        server_thread = threading.Thread(
            target=server.serve_forever, daemon=True
        )
        server_thread.start()
        environment["AYON_SERVER_URL"] = server.url
    elif case["scenario"] != "mapping":
        required_environment = ("AYON_API_KEY", "AYON_SERVER_URL", "AYON_PROJECT_NAME")
        missing_environment = [
            key for key in required_environment if not environment.get(key)
        ]
        if missing_environment:
            message = (
                "--live-server requires environment variables: "
                + ", ".join(missing_environment)
            )
            raise RuntimeError(message)

    command = [str(binary), *benchmark_arguments(args, case)]
    try:
        completed = subprocess.run(
            command,
            cwd=Path(__file__).resolve().parents[2],
            env=environment,
            capture_output=True,
            text=True,
            timeout=args.timeout,
            check=False,
        )
        if completed.returncode != 0:
            message = (
                f"{binary} failed with exit code {completed.returncode}\n"
                f"stdout:\n{completed.stdout}\n"
                f"stderr:\n{completed.stderr}"
            )
            raise RuntimeError(message)
        result = extract_json(completed.stdout)
        validate_result(result, args, case)
    finally:
        if server is not None:
            server.shutdown()
            server.server_close()
            if server_thread is not None:
                server_thread.join(timeout=5)

    if server is not None:
        result["server_requests"], result["server_uris"] = (
            server.state.snapshot()
        )
    return result


def validate_result(
    result: dict[str, Any], args: argparse.Namespace, case: dict[str, str]
) -> None:
    required_keys = (
        "scenario",
        "phase",
        "api_mode",
        "operations",
        "resolved",
        "checksum",
        "wall_ms",
    )
    missing_keys = [key for key in required_keys if key not in result]
    if missing_keys:
        message = f"benchmark metrics missing fields: {missing_keys!r}"
        raise RuntimeError(message)
    expected_phase = case["phase"] or case["api_mode"] or "lookup"
    expected_values = {
        "scenario": case["scenario"],
        "phase": expected_phase,
        "api_mode": case["api_mode"],
        "operations": args.operations,
        "resolved": args.operations,
    }
    for key, expected in expected_values.items():
        if result[key] != expected:
            message = f"benchmark returned {key}={result[key]!r}; expected {expected!r}"
            raise RuntimeError(message)
    for key in ("operations", "resolved", "checksum"):
        if not isinstance(result[key], int) or isinstance(result[key], bool):
            message = f"benchmark metric {key} is not an integer"
            raise RuntimeError(message)  # noqa: TRY004
    if not isinstance(result["wall_ms"], (int, float)) or result["wall_ms"] <= 0:
        message = "benchmark metric wall_ms is not a positive number"
        raise RuntimeError(message)


def median_result(results: list[dict[str, Any]]) -> dict[str, Any]:
    if not results:
        message = "cannot aggregate an empty result set"
        raise ValueError(message)
    exact_keys = (
        "operations",
        "resolved",
        "checksum",
        "server_requests",
        "server_uris",
    )
    timing_keys = (
        "wall_ms",
        "operations_per_second",
        "min_us",
        "p50_us",
        "p95_us",
        "p99_us",
        "max_us",
    )
    aggregated = {
        key: results[0].get(key) for key in ("scenario", "phase", "api_mode")
    }
    for key in exact_keys:
        values = [result[key] for result in results if key in result]
        if values:
            if any(value != values[0] for value in values[1:]):
                message = f"{key} changed between repetitions: {values!r}"
                raise ValueError(message)
            aggregated[key] = values[0]
    for key in timing_keys:
        values = [result[key] for result in results if key in result]
        if values:
            aggregated[key] = statistics.median(values)
    return aggregated


def validate_equivalent(
    baseline: dict[str, Any], candidate: dict[str, Any], case: dict[str, str]
) -> None:
    for key in ("operations", "resolved", "checksum"):
        if key not in baseline or key not in candidate:
            message = f"{case} is missing equivalence metric {key}"
            raise RuntimeError(message)
        if baseline[key] != candidate[key]:
            message = (
                f"{case} produced different {key}: "
                f"baseline={baseline[key]!r}, candidate={candidate[key]!r}"
            )
            raise RuntimeError(message)


def build_cases(args: argparse.Namespace) -> list[dict[str, str]]:
    cases: list[dict[str, str]] = []
    if args.scenario in {"all", "mapping"}:
        cases.append({"scenario": "mapping", "phase": "", "api_mode": ""})
    if args.scenario in {"all", "resolver"}:
        cases.extend(
            {"scenario": "resolver", "phase": phase, "api_mode": ""}
            for phase in args.phases
        )
    if args.scenario in {"all", "api"}:
        cases.extend(
            {"scenario": "api", "phase": "", "api_mode": mode}
            for mode in args.api_modes
        )
    return cases


def main() -> int:  # noqa: C901, PLR0912, PLR0915
    args = parse_args()
    args.candidate = args.candidate.expanduser().resolve()
    if args.baseline:
        args.baseline = args.baseline.expanduser().resolve()
    if args.uri_file:
        args.uri_file = args.uri_file.expanduser().resolve()
    if args.repeats < 1:
        message = "--repeats must be at least one"
        raise SystemExit(message)
    if args.timeout <= 0:
        message = "--timeout must be positive"
        raise SystemExit(message)
    if args.operations < 1 or args.unique_uris < 1 or args.mapping_count < 1:
        message = "workload sizes must be positive"
        raise SystemExit(message)

    builds = [("candidate", args.candidate)]
    if args.baseline:
        builds.insert(0, ("baseline", args.baseline))
    for name, binary in builds:
        if not binary.is_file() or not os.access(binary, os.X_OK):
            message = f"{name} binary is not executable: {binary}"
            raise SystemExit(message)

    report: dict[str, Any] = {
        "configuration": {
            "operations": args.operations,
            "unique_uris": args.unique_uris,
            "hotset": args.hotset,
            "mapping_count": args.mapping_count,
            "warmup": args.warmup,
            "threads": args.threads,
            "seed": args.seed,
            "no_sdf_args": args.no_sdf_args,
            "latency_ms": args.latency_ms,
            "timeout": args.timeout,
            "live_server": args.live_server,
        },
        "runs": [],
        "comparisons": [],
    }

    for case in build_cases(args):
        aggregated_by_build: dict[str, dict[str, Any]] = {}
        raw_by_build: dict[str, list[dict[str, Any]]] = {}
        for build_name, binary in builds:
            raw_results = [
                run_one(binary, args, case) for _ in range(args.repeats)
            ]
            summary = median_result(raw_results)
            aggregated_by_build[build_name] = summary
            raw_by_build[build_name] = raw_results
            report["runs"].append(
                {
                    "build": build_name,
                    "case": case,
                    "repeats": raw_results,
                    "median": summary,
                }
            )

        if "baseline" in aggregated_by_build:
            baseline_repeats = raw_by_build["baseline"]
            candidate_repeats = raw_by_build["candidate"]
            if len(baseline_repeats) != len(candidate_repeats):
                message = "baseline and candidate repeat counts differ"
                raise RuntimeError(message)
            for repeat_index, (baseline_result, candidate_result) in enumerate(
                zip(baseline_repeats, candidate_repeats)  # noqa: B905
            ):
                validate_equivalent(
                    baseline_result,
                    candidate_result,
                    {**case, "repeat": str(repeat_index)},
                )
            baseline = aggregated_by_build["baseline"]
            candidate = aggregated_by_build["candidate"]
            validate_equivalent(baseline, candidate, case)
            comparison = {"case": case}
            for metric in ("wall_ms", "p50_us", "p95_us", "p99_us"):
                baseline_value = baseline.get(metric, 0.0)
                candidate_value = candidate.get(metric, 0.0)
                comparison[f"{metric}_speedup"] = (
                    baseline_value / candidate_value
                    if candidate_value
                    else None
                )
            if (
                "server_requests" in baseline
                and "server_requests" in candidate
            ):
                comparison["server_request_delta"] = (
                    candidate["server_requests"] - baseline["server_requests"]
                )
            else:
                comparison["server_request_delta"] = None
            report["comparisons"].append(comparison)

    print(json.dumps(report, indent=2, sort_keys=True))
    if args.output:
        args.output.write_text(
            json.dumps(report, indent=2, sort_keys=True) + "\n",
            encoding="utf-8",
        )
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, RuntimeError, subprocess.TimeoutExpired, ValueError) as error:
        print(f"run_benchmark.py: {error}", file=sys.stderr)
        raise SystemExit(1) from error
