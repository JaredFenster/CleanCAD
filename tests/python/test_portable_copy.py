"""Portable dependencies and reference repair, using only generated geometry."""
import hashlib
from pathlib import Path
import shutil
import sys

import pytest
import cleancad as cc

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "fixtures"))
from assemblies import nested


def test_portable_nested_copy_survives_originals_moving(tmp_path):
    original = tmp_path / "original"
    f = nested(original)
    before = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in original.iterdir() if p.is_file()}
    packed = f["top"].portable_copy(tmp_path / "portable")
    assert packed["files"] == 5
    assert before == {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in original.iterdir() if p.is_file()}
    original.rename(tmp_path / "original-hidden")
    shutil.move(tmp_path / "portable", tmp_path / "moved")
    copy = cc.open(str(tmp_path / "moved" / Path(packed["entry"]).name))
    assert len(copy.bodies) == len(f["top"].bodies)
    assert all(r["state"] == "found" and Path(r["path"]).is_relative_to(tmp_path / "moved") for r in copy.dependency_tree)
    assert all(r["state"] == "current" for r in copy.references)
    with pytest.raises(Exception, match="already exist"):
        copy.portable_copy(tmp_path / "moved")


def test_unique_search_ambiguous_search_and_undo(tmp_path):
    f = nested(tmp_path / "original")
    mid = f["mid"]
    old = Path(f["paths"]["Sub"])
    elsewhere = tmp_path / "elsewhere"
    elsewhere.mkdir()
    new = elsewhere / old.name
    shutil.move(old, new)
    result = mid.find_missing_references(elsewhere)
    assert len(result["replacements"]) == 1
    assert mid.repair_references(result["replacements"]) == 1
    assert not any(r["state"] == "missing" for r in mid.references)
    mid.undo()
    assert any(r["state"] == "missing" for r in mid.references)
    duplicate = elsewhere / "duplicate"
    duplicate.mkdir()
    shutil.copy(new, duplicate / new.name)
    assert not mid.find_missing_references(elsewhere)["replacements"]
    with pytest.raises(Exception, match="Locate these references"):
        mid.portable_copy(tmp_path / "incomplete")
    assert not (tmp_path / "incomplete").exists()


def test_repair_validates_every_replacement_before_changes(tmp_path):
    f = nested(tmp_path / "original")
    before = f["top"].references
    with pytest.raises(Exception):
        f["top"].repair_references({f["paths"]["Mid"]: f["paths"]["Sub"], f["paths"]["Plate"]: str(tmp_path / "absent.ccd")})
    assert f["top"].references == before


def test_duplicate_basenames_are_bundled_separately(tmp_path):
    f = nested(tmp_path / "original")
    other = tmp_path / "other"
    other.mkdir()
    same_name = other / "Plate.ccd"
    shutil.copy(f["paths"]["Pin"], same_name)
    f["top"].insert_design(str(same_name), transform=(200, 0, 0))
    packed = f["top"].portable_copy(tmp_path / "portable")
    assert packed["files"] == 6
    copied = list((tmp_path / "portable").rglob("Plate.ccd"))
    assert len(copied) == 2
    assert all(r["state"] == "found" for r in cc.open(packed["entry"]).dependency_tree)


def test_pending_position_is_copied_without_changing_original(tmp_path):
    f = nested(tmp_path / "original")
    top = f["top"]
    top.drive("Hinge", 25, commit=False)
    depth = top._doc.undo_depth
    packed = top.portable_copy(tmp_path / "portable")
    assert top.position_pending and top._doc.undo_depth == depth
    assert abs(cc.open(packed["entry"]).joint_value("Hinge") - 25) < 1e-6
