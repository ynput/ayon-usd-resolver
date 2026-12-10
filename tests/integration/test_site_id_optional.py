"""A service-account resolver can resolve AYON URIs without a site ID."""

from __future__ import annotations

import os
from pathlib import Path

from lib.proc import run_probe


def test_service_account_resolves_without_site_id(project, tmp_path: Path) -> None:
    home = tmp_path / "home"
    home.mkdir()
    base_env = {
        "AYON_SERVER_URL": os.environ["AYON_SERVER_URL"],
        "AYON_API_KEY": os.environ["AYON_API_KEY"],
        "AYON_PROJECT_NAME": project.project,
        "HOME": str(home),
    }

    for name, site_id in (("missing-site-id", None), ("empty-site-id", "")):
        result = run_probe(
            root=project.root_uri,
            uris=project.uris,
            base_env=base_env,
            # run_probe intentionally accepts None to remove a variable from the child process.
            knobs={"AYON_SITE_ID": site_id},  # type: ignore[arg-type]
            workdir=tmp_path,
            name=name,
        )
        assert result.ok, result.describe()
        assert result.resolved == project.expected, result.describe()
