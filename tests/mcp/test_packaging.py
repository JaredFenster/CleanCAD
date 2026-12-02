import importlib.util
import os
from pathlib import Path
import tomllib

import pytest


def test_runtime_contains_installable_mcp_with_notices_and_hashes(tmp_path):
    root = Path(__file__).resolve().parents[2]
    spec = importlib.util.spec_from_file_location("mcp_packaging_updater", root / "py/cleancad/_updater.py")
    updater = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(updater)
    build = tmp_path / "build"
    (build / "py/cleancad").mkdir(parents=True)
    (build / "py/cleancad/__init__.py").write_text("# fixture")
    exe = build / ("cleancad.exe" if os.name == "nt" else "app/cleancad")
    exe.parent.mkdir(parents=True, exist_ok=True)
    exe.write_bytes(b"fixture executable")
    staged = tmp_path / "release"
    updater.package_runtime(build, root, staged, {})
    manifest = updater.verify_package(staged)
    package = staged / "mcp"
    assert tomllib.loads((package / "pyproject.toml").read_text())["project"]["name"] == "cleancad-mcp"
    for file in ["pyproject.toml", "LICENSE", "NOTICE", "docs/mcp.md", "integrations/mcp/cleancad_mcp/server.py",
                 "integrations/mcp/cleancad_mcp/bridge.py", "integrations/mcp/cleancad_mcp/__main__.py"]:
        assert (package / file).read_bytes() == (root / file).read_bytes()
        assert "mcp/" + file in manifest["files"]
    assert not list(package.rglob("*.pyc")) and not list(package.rglob("*.egg-info"))
    (package / "integrations/mcp/cleancad_mcp/server.py").write_text("tampered")
    with pytest.raises(RuntimeError, match="integrity"):
        updater.verify_package(staged)
