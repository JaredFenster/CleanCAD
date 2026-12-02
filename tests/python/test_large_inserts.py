"""Large stored inserts append distinct bodies while preserving names, looks and immutable history."""
import cleancad as cc


def test_insert_body_creation_matches_search_path(tmp_path, monkeypatch):
    part = cc.Design("Many bodies", show=False)
    for i in range(48):
        part.box("Piece%d" % i, length=4 + i % 3, width=3, height=2, center=(i * 8, 0))
    for i, body in enumerate(part.bodies):
        part.rename_body(body["id"], "Piece %d" % i)
        part.appearance(body["id"], "#cd7042" if i % 2 else "#4466bb")
    path = tmp_path / "many.ccd"
    part.save(path)
    second_path = tmp_path / "many_second.ccd"
    part.save(second_path)

    def run(linear):
        if linear:
            monkeypatch.setenv("CLEANCAD_TEST_LINEAR_NEW_BODIES", "1")
        else:
            monkeypatch.delenv("CLEANCAD_TEST_LINEAR_NEW_BODIES", raising=False)
        d = cc.Design("Inserts", show=False)
        d.box("Lead", length=5, width=5, height=5, center=(-20, 0))
        d.insert_design(path, name="First")
        d.insert_design(second_path, name="Second", transform=(0, 12, 0))
        feature = next(f for f in d._metadata()["features"] if f["type"] == "external_design")
        d._op("feature.edit", feature=feature["id"], data={"_test_revision": "rebuild"})
        original = d.bodies
        assert not d.errors and len(original) == 97
        assert len({b["id"] for b in original}) == 97
        assert [b["display_color"] for b in original[1:]] == [
            "#cd7042" if i % 2 else "#4466bb" for i in range(48)] * 2
        d.delete("Lead")
        without = d.bodies
        assert len(without) == 96
        d.undo()
        assert d.bodies == original
        d.redo()
        assert d.bodies == without
        saved = tmp_path / ("linear.ccd" if linear else "append.ccd")
        d.save(saved)
        opened = cc.open(saved, show=False)
        assert opened.info()["built"] == 0
        assert opened.bodies == without
        return original, without

    assert run(True) == run(False)
