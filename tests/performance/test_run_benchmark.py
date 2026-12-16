import json
import threading
from urllib.request import Request, urlopen

import pytest
from run_benchmark import MockAyonServer, extract_json, median_result

EXPECTED_RESPONSE_COUNT = 2
EXPECTED_MEDIAN_WALL_MS = 12.0
EXPECTED_HTTP_VERSION = 11


def test_extract_json_uses_the_metrics_line() -> None:
    result = extract_json('logger output\n{"scenario":"mapping","wall_ms":1.25}\n')

    assert result == {"scenario": "mapping", "wall_ms": 1.25}


def test_median_result_preserves_case_labels() -> None:
    result = median_result(
        [
            {"scenario": "resolver", "phase": "warm", "api_mode": "", "wall_ms": 10.0},
            {"scenario": "resolver", "phase": "warm", "api_mode": "", "wall_ms": 14.0},
        ]
    )

    assert result["scenario"] == "resolver"
    assert result["phase"] == "warm"
    assert result["wall_ms"] == EXPECTED_MEDIAN_WALL_MS


def test_median_result_rejects_divergent_workload_results() -> None:
    with pytest.raises(ValueError, match="checksum changed"):
        median_result(
            [
                {
                    "scenario": "resolver",
                    "phase": "warm",
                    "api_mode": "",
                    "operations": 10,
                    "resolved": 10,
                    "checksum": 1,
                    "wall_ms": 10.0,
                },
                {
                    "scenario": "resolver",
                    "phase": "warm",
                    "api_mode": "",
                    "operations": 10,
                    "resolved": 10,
                    "checksum": 2,
                    "wall_ms": 11.0,
                },
            ]
        )


def test_mock_server_matches_ayon_resolve_contract() -> None:
    server = MockAyonServer(0.0)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        request = Request(  # noqa: S310 - URL is local mock server
            f"{server.url}/api/resolve?pathOnly=true",
            data=json.dumps({"uris": ["ayon://bench/a", "ayon://bench/b"]}).encode(),
            headers={"Content-Type": "application/json"},
        )
        with urlopen(request) as response:  # noqa: S310 - URL is local mock server
            payload = json.load(response)

        assert response.version == EXPECTED_HTTP_VERSION
        assert len(payload) == EXPECTED_RESPONSE_COUNT
        assert payload[0]["uri"] == "ayon://bench/a"
        assert payload[0]["entities"][0]["filePath"].endswith(".usd")
        assert server.state.snapshot() == (1, EXPECTED_RESPONSE_COUNT)
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=5)
