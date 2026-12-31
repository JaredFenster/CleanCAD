"""Round trips through a real local Git index and a second checkout. All geometry is generated."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import zipfile

import pytest
import cleancad as cc

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/fixtures"))
sys.path.insert(0, str(ROOT / "scripts"))
from assemblies import nested
import cleancad_git


def git(root, *args):
    result = subprocess.run(["git", "-c", "user.name=CleanCAD Test", "-c", "user.email=test@example.invalid",
                             "-c", "commit.gpgsign=false", *args], cwd=root, capture_output=True, text=True)
    assert result.returncode == 0, result.stderr
    return result.stdout


def part(path, width=10):
    d = cc.Design(path.stem, show=False)
    d.param("w", f"{width} mm")
    d.box("Block", "w", 5, 2)
    d.save(path)
    return d


def read(path):
    with zipfile.ZipFile(path) as archive:
        assert archive.namelist() == ["design.json"]
        return json.loads(archive.read("design.json"))


@pytest.mark.skipif(not shutil.which("git"), reason="requires Git")
def test_clone_edit_update_and_staged_snapshot(tmp_path):
    f = nested(tmp_path / "sources")
    repo = tmp_path / "design repo"
    before = {p: p.read_bytes() for p in (tmp_path / "sources").iterdir() if p.is_file()}
    result = f["top"].portable_copy(repo, git_project=True)
    assert all(p.read_bytes() == original for p, original in before.items())
    assert result["files"] == 5 and Path(result["entry"]) == repo / "assemblies/Top.cca"
    assert not (repo / "manifest.json").exists()
    assert json.loads((repo / "cleancad.project.json").read_bytes())["entries"] == ["assemblies/Top.cca"]
    with pytest.raises(Exception, match="already exist"):
        f["top"].portable_copy(repo, git_project=True)
    git(repo, "init")
    git(repo, "add", ".")
    assert cleancad_git.check(repo, staged=True) == 5
    git(repo, "commit", "-m", "Initial assembly")
    clone = tmp_path / "clone"
    git(tmp_path, "clone", "--no-hardlinks", str(repo), str(clone))
    top = cc.open(clone / "assemblies/Top.cca", show=False)
    assert not top.errors and len(top.bodies) == len(f["top"].bodies)
    assert all(Path(r["path"]).is_relative_to(clone) and r["state"] == "found" for r in top.dependency_tree)
    assert all(r["state"] == "current" for r in top.references)
    top.save(top.path)
    assert not git(clone, "status", "--porcelain")
    plate = cc.open(clone / "parts/Plate.ccd", show=False)
    plate.edit("E", distance="8 mm")
    cc.Project(clone / "parts").save(plate, "Plate")
    assert ".versions" not in git(clone, "status", "--porcelain")
    with pytest.raises(ValueError, match="stale link to parts/Plate.ccd"):
        cleancad_git.check(clone)
    assert cleancad_git.check(clone, staged=True) == 5  # staged content is still the original
    git(clone, "add", "parts")
    assert not top.update_references()["missing"]
    top.save(top.path)
    cc._native.wait_for_writes()
    assert cleancad_git.check(clone) == 5
    with pytest.raises(ValueError, match="stale link to parts/Plate.ccd"):
        cleancad_git.check(clone, staged=True)  # updated on disk, still missing from the commit
    git(clone, "add", "assemblies")
    assert cleancad_git.check(clone, staged=True) == 5
    assert all(r["state"] == "current" for r in cc.open(top.path, show=False).references)
    converter = f'"{Path(sys.executable).as_posix()}" "{Path(cleancad_git.__file__).as_posix()}" textconv'
    diff = git(clone, "-c", f"diff.cleancad.textconv={converter}", "diff", "--cached", "--", "parts/Plate.ccd")
    assert "8 mm" in diff and "Binary files" not in diff
    assert "merge: unset" in git(clone, "check-attr", "merge", "--", "parts/Plate.ccd")
    git(clone, "rm", "--cached", "parts/Pin.ccd")
    with pytest.raises(ValueError, match="missing or invalid design parts/Pin.ccd"):
        cleancad_git.check(clone, staged=True)


def test_first_save_repeated_placement_and_missing_link(tmp_path, monkeypatch):
    repo = tmp_path / "repo"
    part(tmp_path / "Base.ccd").portable_copy(repo, git_project=True)
    source = repo / "parts/Base.ccd"
    owner = repo / "assemblies/holder.cca"
    owner.parent.mkdir(exist_ok=True)
    asm = cc.Design("Holder", kind="assembly", show=False)
    first = asm.insert_design(source)
    asm.save(owner)
    data = read(owner)["features"][0]["data"]
    assert data["source"] == data["relative"] == "../parts/Base.ccd"
    again = cc.open(owner, show=False)
    assert again.insert_design(source).component == first.component
    again.mirror_component(first)
    assert not again.errors
    again.save(owner)
    assert cleancad_git.check(repo) == 2
    saved = owner.read_bytes()
    again.insert_design(tmp_path / "Base.ccd")
    with pytest.raises(Exception, match="outside this Git project"):
        again.save(owner)
    assert owner.read_bytes() == saved
    # Neither the beside-file fallback nor the current directory may replace a missing portable source.
    source.rename(owner.parent / source.name)
    monkeypatch.chdir(tmp_path)
    assert all(r["state"] == "missing" for r in cc.open(owner, show=False).references)


def test_flexible_and_derived_sources_with_duplicate_basenames(tmp_path):
    a, b = tmp_path / "a", tmp_path / "b"
    a.mkdir()
    b.mkdir()
    part(a / "Bar.ccd")
    part(b / "Bar.ccd", 20)
    derived = cc.Design("Derived", show=False)
    derived.derive(b / "Bar.ccd")
    derived.save(b / "Derived.ccd")
    sub = cc.Design("Sub", kind="assembly", show=False)
    sub.insert_design(a / "Bar.ccd")
    sub.save(a / "Sub.cca")
    top = cc.Design("Main", kind="assembly", show=False)
    top.insert_design(a / "Sub.cca", flexible=True)
    top.insert_design(b / "Derived.ccd")
    repo = tmp_path / "new"
    result = top.portable_copy(repo, git_project=True)
    assert result["files"] == cleancad_git.check(repo) == 5
    assert {p.name for p in (repo / "parts").glob("Bar*.ccd")} == {"Bar.ccd", "Bar-2.ccd"}
    a.rename(tmp_path / "gone")
    b.rename(tmp_path / "away")
    opened = cc.open(result["entry"], show=False)
    assert not opened.errors and all(r["state"] == "found" for r in opened.dependency_tree)
    assert any(Path(r["path"]) == repo / "assemblies/Sub.cca" for r in opened.dependency_tree)
    assert sorted(round(b["volume"]) for b in opened.bodies) == [100, 200]


def test_pinned_broken_and_stale_references(tmp_path):
    path = tmp_path / "Plate.ccd"
    plate = part(path)
    top = cc.Design("Top", kind="assembly", show=False)
    top.insert_design(path)
    ref = top.references[0]["id"]
    plate.set(w="25 mm")
    plate.save(path)
    top.portable_copy(tmp_path / "stale", git_project=True)
    with pytest.raises(ValueError, match="stale link"):
        cleancad_git.check(tmp_path / "stale")
    top.pin_reference(ref)
    copy = top.portable_copy(tmp_path / "pinned", git_project=True)
    assert cleancad_git.check(copy["folder"]) == 2
    assert cc.open(copy["entry"], show=False).references[0]["state"] == "pinned"
    top.break_reference(ref)
    copy = top.portable_copy(tmp_path / "detached", git_project=True)
    assert cleancad_git.check(copy["folder"]) == 1
    assert cc.open(copy["entry"], show=False).bodies


def test_sketch_backlink_and_project_versions(tmp_path):
    plate = part(tmp_path / "Plate.ccd")
    rig = cc.Design("Rig", kind="assembly", show=False)
    rig.insert_design(plate.path)
    rig.sketch("Layout", "XY").circle((2, 2), d="1 mm")
    rig.save(tmp_path / "Rig.cca")
    plate.sketch_from_assembly(rig.path, "Layout")
    plate.save(plate.path)
    rig.update_references()
    repo = tmp_path / "project"
    copy = rig.portable_copy(repo, git_project=True)
    assert cleancad_git.check(repo) == 2
    assert cc.open(repo / "parts/Plate.ccd", show=False).references[0]["state"] == "linked"
    asm = cc.open(copy["entry"], show=False)
    project = cc.Project(repo / "assemblies")
    project.save(asm, "Rig")
    assert project.open("Rig", version=1, show=False).references[0]["state"] == "current"
    source = cc.open(repo / "parts/Plate.ccd", show=False)
    clean = source.portable_copy(tmp_path / "from part", git_project=True)
    assert cleancad_git.check(clean["folder"]) == 2
    source.set(w="30 mm")
    dirty = source.portable_copy(tmp_path / "from edited part", git_project=True)
    with pytest.raises(ValueError, match="stale link to parts/Plate.ccd"):
        cleancad_git.check(dirty["folder"])


def test_save_as_keeps_live_references_and_rename_follows_between_folders(tmp_path):
    repo = tmp_path / "repo"
    source = part(tmp_path / "stock.ccd")
    asm = cc.Design("Holder", kind="assembly", show=False)
    asm.insert_design(source.path)
    copy = asm.portable_copy(repo, git_project=True)
    again = cc.open(copy["entry"], show=False)
    nested_path = repo / "assemblies/spares/Second.cca"
    nested_path.parent.mkdir()
    again.save(nested_path)
    assert again.references[0]["state"] == "current"
    again.save(nested_path)
    assert read(nested_path)["features"][0]["data"]["source"] == "../../parts/stock.ccd"
    assert cleancad_git.check(repo) == 3
    changed = cc.Project(repo / "parts").rename("stock", "bar")
    assert {Path(p) for p in changed} == {nested_path, Path(copy["entry"])}
    assert cleancad_git.check(repo) == 3
    assert Path(cc.open(nested_path, show=False).references[0]["path"]) == repo / "parts/bar.ccd"


def test_checker_refuses_external_links_and_an_invalid_manifest(tmp_path):
    repo = tmp_path / "repo"
    copy = part(tmp_path / "part.ccd").portable_copy(repo, git_project=True)
    manifest = repo / "cleancad.project.json"
    manifest.write_text(json.dumps({"format": "cleancad-git", "version": 1, "entries": ["../part.ccd"]}))
    with pytest.raises(ValueError, match="leaves the project"):
        cleancad_git.check(repo)
    manifest.write_text("{}")
    file = Path(copy["entry"])
    saved = file.read_bytes()
    with pytest.raises(Exception, match="Invalid or unsupported"):
        cc.open(file, show=False).save(file)
    assert file.read_bytes() == saved
