"""The native reservation guard also covers hidden documents and alternate handles to a saved file."""
import contextlib
import json

import pytest
import cleancad as cc
from cleancad import _native as native


@contextlib.contextmanager
def entry(owner):
    native.agent_begin(owner, owner)
    try:
        yield
    finally:
        native.agent_end()


@pytest.fixture(autouse=True)
def cleanup():
    yield
    for owner in ("mechanical", "electrical"):
        native.agent_disconnect(owner)


def test_file_alias_and_save_as_conflicts(tmp_path):
    path = tmp_path / "shared.ccd"
    original = cc.Design("Shared", show=False)
    original.save(str(path))
    alias = cc.open(str(path), show=False)
    with entry("mechanical"):
        original.param("width", 20)
    # Window Save As/reference writers run outside the REPL TLS, but cannot overwrite a different held document either.
    with pytest.raises(cc.OpError, match="reserved by mechanical"):
        alias.save(str(path))
    with entry("electrical"):
        with pytest.raises(cc.OpError, match="reserved by mechanical"):
            alias.param("width", 90)
        with pytest.raises(cc.OpError, match="reserved by mechanical"):
            cc.open(str(tmp_path / "." / "shared.ccd"), show=False)
        other = cc.Design("Other", show=False)
        with pytest.raises(cc.OpError, match="reserved by mechanical"):
            other.save(str(path))
    with entry("mechanical"):
        cc.app.release(original)
    with entry("electrical"):
        alias.param("width", 40)
    with entry("mechanical"):
        with pytest.raises(cc.OpError, match="reserved by electrical"):
            original.param("width", 21)


def test_release_transaction_and_disconnect_rollback():
    d = cc.Design("Private", show=False)
    with entry("mechanical"):
        cc.app.agent("Mechanism")
        d.param("width", 20)
        before = d._doc.definition_json()
        d._doc.begin("unfinished")
        d.param("extra", 30)
        with pytest.raises(cc.OpError, match="transaction/batch"):
            cc.app.release(d)
        assert cc.app.agent()["name"] == "Mechanism"
    native.agent_disconnect("mechanical")
    assert d._doc.definition_json() == before
    with entry("electrical"):
        cc.app.reserve(d)
        assert cc.app.agent()["documents"][0]["name"] == "Private"
        cc.app.release()
        assert cc.app.agent()["documents"] == []


def test_read_claims_and_expired_handle_does_not_keep_lock():
    d = cc.Design("Private", show=False)
    with entry("mechanical"):
        d.bodies
    with entry("electrical"):
        with pytest.raises(cc.OpError, match="reserved by mechanical"):
            d.bodies
    del d
    with entry("mechanical"):
        assert json.loads(native.agent_session())["documents"] == []


def test_ordinary_scripts_do_not_create_session_leases():
    d = cc.Design("Ordinary", show=False)
    d.param("width", 10)
    assert cc.app.agent() is None
    with pytest.raises(cc.OpError, match="REPL session"):
        cc.app.reserve(d)


def test_explicit_sessions_keep_ownership_and_release_after_errors():
    from cleancad.automation import Session
    a, b = Session("First client"), Session("Second client")
    d = cc.Design("Session fixture", show=False)
    try:
        with a.entry(compile("pass", "arbitrary.py", "exec")):
            cc.app.reserve(d)
            owner = cc.app.agent()["id"]
        assert cc.app.agent() is None
        with b.entry():
            with pytest.raises(cc.OpError, match="reserved"):
                d.bodies
        with pytest.raises(ValueError, match="fixture"):
            with a.entry():
                assert cc.app.agent()["id"] == owner
                raise ValueError("fixture")
        assert cc.app.agent() is None
        with a.entry():
            assert cc.app.agent()["documents"][0]["name"] == "Session fixture"
            with pytest.raises(RuntimeError, match="nest"):
                with b.entry():
                    pass
            assert cc.app.agent()["id"] == owner
            cc.app.release()
            assert cc.app.agent()["documents"] == []
        with b.entry():
            cc.app.reserve(d)
            cc.app.release()
    finally:
        a.close()
        b.close()
    with pytest.raises(RuntimeError, match="closed"):
        with a.entry():
            pass


def test_session_disconnect_rolls_back_unfinished_transaction():
    from cleancad.automation import Session
    session = Session()
    d = cc.Design("Rollback fixture", show=False)
    d.param("width", 10)
    with session.entry():
        transaction = d.transaction("Incomplete")
        transaction.__enter__()
        d.set(width=25)
    session.close()
    assert d.params["width"] == 10
    assert cc.app.agent() is None


def test_session_scope_reuses_native_owner_between_pieces():
    from cleancad.automation import Session
    session = Session("Grouped execution")
    try:
        with session.scope():
            owner = cc.app.agent()["id"]
            for _ in range(3):
                with session.entry(entry_id="one-request"):
                    assert cc.app.agent()["id"] == owner
                assert cc.app.agent()["id"] == owner
            with pytest.raises(RuntimeError, match="outside"):
                session.close()
        assert cc.app.agent() is None
    finally:
        session.close()
