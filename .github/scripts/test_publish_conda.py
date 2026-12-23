"""Offline tests using synthetic Actions archives and Anaconda responses."""

import base64
import hashlib
import io
import json
from pathlib import Path
import re
import subprocess
import sys
import tarfile
from unittest.mock import Mock
import zipfile

import pytest
import yaml

import publish_conda as pub


@pytest.fixture(autouse=True)
def offline(tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    monkeypatch.setattr(pub.urllib.request, "urlopen", Mock(side_effect=AssertionError))
    monkeypatch.setenv("RUNNER_TEMP", str(tmp_path))
    monkeypatch.setenv("BINSTAR_API_TOKEN", "mock")


def package(target, flavor="release", **override):
    build = f"{flavor}_py313habc0123_0"
    name = f"stipy-3.8.0-{build}"
    index = dict(name="stipy", subdir=target, version="3.8.0", build_number=0,
                 build=build, depends=["python >=3.13"])
    index.update(override)
    data = json.dumps(index).encode()
    info = io.BytesIO()
    with tarfile.open(fileobj=info, mode="w") as archive:
        entry = tarfile.TarInfo("info/index.json")
        entry.size = len(data)
        archive.addfile(entry, io.BytesIO(data))
    conda = io.BytesIO()
    with zipfile.ZipFile(conda, "w") as archive:
        archive.writestr("metadata.json", '{"conda_pkg_format_version":2}')
        archive.writestr(f"info-{name}.tar.zst", subprocess.check_output(
            ["zstd", "-c"], input=info.getvalue()))
        archive.writestr(f"pkg-{name}.tar.zst", b"")
    result = io.BytesIO()
    with zipfile.ZipFile(result, "w") as archive:
        archive.writestr(name + ".conda", conda.getvalue())
    return result.getvalue()


def mock_run(monkeypatch, kind="Release", **override):
    sha = "a" * 40
    run = dict(id=51425716440, repository=dict(full_name=pub.REPO),
               head_repository=dict(full_name=pub.REPO), event="workflow_dispatch",
               head_branch="master", status="completed", conclusion="success",
               path=pub.WORKFLOW, workflow_id=42, head_sha=sha, head_commit=dict(id=sha),
               display_title=f"Conda {kind} package from master")
    artifacts, blobs = [], {}
    for i, target in enumerate(pub.TARGETS, 1):
        blob = package(target, pub.FLAVORS[kind][0], **override)
        blobs[f"actions/artifacts/{i}/zip"] = blob
        artifacts.append(dict(name=f"stipy-{target}-{kind}", id=i, expired=False,
                              digest="sha256:" + hashlib.sha256(blob).hexdigest()))
    responses = {
        "actions/runs/51425716440": run,
        "actions/workflows/conda-package.yml": dict(id=42),
        "actions/runs/51425716440/artifacts?per_page=100": dict(total_count=3, artifacts=artifacts),
        f"compare/{sha}...master": dict(status="ahead"),
        f"contents/{pub.WORKFLOW}?ref={sha}": dict(content=base64.b64encode(
            (pub.ROOT / pub.WORKFLOW).read_bytes())),
        f"contents/sti3_version.json?ref={sha}": dict(content=base64.b64encode(
            b'{"version":"3.8.0","build_number":0}')),
    }
    monkeypatch.setattr(pub, "api", responses.__getitem__)
    monkeypatch.setattr(pub, "github", lambda url: io.BytesIO(blobs[url]))
    return run, artifacts, blobs


def discover():
    return pub.discover("51425716440", "3.8.0", "0", "master")


@pytest.mark.parametrize("field,value", [
    ("head_repository", dict(full_name="other/sti3")), ("head_sha", "b" * 40),
    ("event", "push"), ("conclusion", "failure"), ("head_branch", "fork"),
    ("workflow_id", 43), ("path", "other.yml"), ("status", "in_progress"),
])
def test_reject_untrusted_source(monkeypatch, field, value):
    run, _, _ = mock_run(monkeypatch)
    run[field] = value
    with pytest.raises(ValueError):
        discover()


@pytest.mark.parametrize("field,value", [("expired", True), ("digest", "sha256:bad"),
                                         ("name", "stipy-win-64-Release"), ("id", 2)])
def test_reject_bad_set(monkeypatch, field, value):
    _, artifacts, _ = mock_run(monkeypatch)
    artifacts[0][field] = value
    with pytest.raises(ValueError):
        discover()


def test_wrong_source_version_and_missing_target(monkeypatch):
    _, artifacts, _ = mock_run(monkeypatch)
    with pytest.raises(ValueError, match="Source version"):
        pub.discover("51425716440", "3.8.0", "1", "master")
    artifacts.pop()
    with pytest.raises(ValueError, match="Incomplete"):
        discover()


@pytest.mark.parametrize("override", [dict(build_number=1), dict(name="fake"), dict(build="x")])
def test_reject_index(monkeypatch, override):
    mock_run(monkeypatch, **override)
    with pytest.raises(ValueError, match="metadata"):
        pub.fetch(discover(), "linux-64", inspect=True)


def test_reject_changed_archive(monkeypatch):
    _, _, blobs = mock_run(monkeypatch)
    blobs["actions/artifacts/1/zip"] += b"changed"
    with pytest.raises(ValueError, match="Artifact digest"):
        pub.fetch(discover(), "linux-64", inspect=True)


def staged(monkeypatch, kind="Release"):
    mock_run(monkeypatch, kind)
    manifest = discover()
    for target in pub.TARGETS:
        pub.fetch(manifest, target, inspect=True)
    return manifest


def remote(manifest):
    return {f"{target}/{item['name']}": dict(sha256=item["sha256"], labels=[manifest["label"]])
            for target, item in manifest["files"].items()}


@pytest.mark.parametrize("kind,label", [("Release", "main"), ("RelWithDebInfo", "dev")])
def test_resume_and_verify(monkeypatch, kind, label):
    manifest = staged(monkeypatch, kind)
    expected = remote(manifest)
    partial = expected.copy()
    missing = next(iter(partial))
    partial.pop(missing)
    monkeypatch.setattr(pub, "remote_files", Mock(side_effect=[partial, expected]))
    client = Mock()
    monkeypatch.setattr(subprocess, "run", client)
    pub.publish(manifest)
    assert client.call_count == 1
    assert client.call_args.args[0] == ["anaconda", "upload", "--user", "hoganlab",
                                        "--label", label, str(Path("packages") / missing)]


@pytest.mark.parametrize("conflict", [dict(sha256="other"), dict(labels=["main", "dev"])])
@pytest.mark.parametrize("before", [True, False])
def test_reject_conflict(monkeypatch, conflict, before):
    manifest = staged(monkeypatch)
    last = list(remote(manifest).items())[-1]
    last[1].update(conflict)
    responses = [dict([last])] if before else [{}, dict([last])]
    monkeypatch.setattr(pub, "remote_files", Mock(side_effect=responses))
    client = Mock()
    monkeypatch.setattr(subprocess, "run", client)
    with pytest.raises(ValueError, match="Conflicting"):
        pub.publish(manifest)
    assert client.call_count == (0 if before else 3)


def test_recheck_before_upload(monkeypatch):
    manifest = staged(monkeypatch)
    next(Path("packages").rglob("*.conda")).write_bytes(b"changed")
    with pytest.raises(ValueError, match="Staged"):
        pub.publish(manifest)


def test_plan_without_secret(monkeypatch):
    manifest = staged(monkeypatch)
    monkeypatch.delenv("BINSTAR_API_TOKEN")
    monkeypatch.setenv("MANIFEST", json.dumps(manifest))
    monkeypatch.setattr(sys, "argv", ["script", "plan"])
    monkeypatch.setattr(pub.urllib.request, "urlopen", lambda *a, **kw:
                        io.BytesIO(b'{"distributions":[]}'))
    pub.main()


def test_workflow_boundaries():
    text = (pub.ROOT / ".github/workflows/publish-conda.yml").read_text()
    workflow = yaml.load(text, Loader=yaml.BaseLoader)
    assert list(workflow["on"]) == ["workflow_dispatch"]
    assert workflow["on"]["workflow_dispatch"]["inputs"]["dry_run"]["default"] == "true"
    publish = workflow["jobs"]["publish"]
    assert publish["environment"] == "anaconda-production"
    assert "inputs.dry_run == false" in publish["if"]
    assert set(publish["needs"]) == {"validate", "native", "plan"}
    assert "secrets.ANACONDA_API_TOKEN" in str(publish["steps"][-1])
    assert text.count("secrets.") == 1
    for job in workflow["jobs"].values():
        for step in job["steps"]:
            if "uses" in step:
                assert re.fullmatch(r"[^@]+@[a-f0-9]{40}", step["uses"])


def test_native_install_and_library_identity(monkeypatch):
    manifest = staged(monkeypatch)
    target = "linux-64"
    record = manifest["files"][target]
    conda = Mock()
    monkeypatch.setattr(subprocess, "run", conda)
    pub.install(manifest, target)
    create, smoke = [call.args[0] for call in conda.call_args_list]
    assert "python=3.13" in create and "stipy=3.8.0=" + record["build"] in create
    assert create[3:5] == smoke[2:4]
    assert smoke[-2:] == ["smoke", target] and "-I" in smoke
    data = json.loads(Path("packages/linux-64/repodata.json").read_text())
    assert data["packages.conda"][record["name"]]["sha256"] == record["sha256"]
    version = Mock(version="3.8.0", buildNumber=0, buildString=record["build"],
                   gitCommit=manifest["sha"], gitDirty=False, metadata={"cmake_build_type": "Release"})
    pub.validate_library(version, manifest, record)
    for key in ("version", "buildNumber", "buildString", "gitCommit", "gitDirty", "metadata"):
        with monkeypatch.context() as patch:
            patch.setattr(version, key, {"cmake_build_type": "Debug"} if key == "metadata" else "wrong")
            with pytest.raises(ValueError, match="Installed library"):
                pub.validate_library(version, manifest, record)


def test_manifest_round_trip(monkeypatch, tmp_path):
    mock_run(monkeypatch)
    for key, value in dict(SOURCE_RUN="51425716440", VERSION="3.8.0", BUILD_NUMBER="0",
                           GITHUB_SHA="master", GITHUB_STEP_SUMMARY="summary",
                           GITHUB_OUTPUT="output").items():
        monkeypatch.setenv(key, value)
    monkeypatch.setattr(sys, "argv", ["script", "validate"])
    pub.main()
    encoded = Path("output").read_text().strip().removeprefix("manifest=")
    assert hashlib.sha256(encoded.encode()).hexdigest() in Path("summary").read_text()
    monkeypatch.setenv("MANIFEST", encoded)
    monkeypatch.setattr(sys, "argv", ["script", "stage"])
    monkeypatch.setattr(pub, "PACKAGES", tmp_path / "fresh")
    pub.main()
    for target, record in json.loads(encoded)["files"].items():
        assert pub.digest(pub.PACKAGES / target / record["name"]) == record["sha256"]


def test_wrong_filename(monkeypatch):
    _, artifacts, blobs = mock_run(monkeypatch)
    archive = io.BytesIO()
    with zipfile.ZipFile(archive, "w") as out:
        out.writestr("../stipy-3.8.0-release_py313habc0123_0.conda", b"")
    blobs["actions/artifacts/1/zip"] = archive.getvalue()
    artifacts[0]["digest"] = "sha256:" + hashlib.sha256(archive.getvalue()).hexdigest()
    with pytest.raises(ValueError, match="filename"):
        pub.fetch(discover(), "linux-64", inspect=True)


def test_wrong_artifact_source(monkeypatch):
    _, artifacts, _ = mock_run(monkeypatch)
    artifacts[0]["workflow_run"] = {"id": 51425716440, "head_sha": "b" * 40}
    with pytest.raises(ValueError, match="another run or commit"):
        discover()


@pytest.mark.parametrize("status", ["behind", "diverged"])
def test_require_master_ancestor(monkeypatch, status):
    mock_run(monkeypatch)
    api = pub.api
    monkeypatch.setattr(pub, "api", lambda path:
                        dict(status=status) if path.startswith("compare/") else api(path))
    with pytest.raises(ValueError, match="master history"):
        discover()


def test_remote_release_errors(monkeypatch):
    def failure(code):
        return pub.urllib.error.HTTPError("mock", code, "error", {}, None)

    responses = Mock(side_effect=[failure(404), failure(503)])
    monkeypatch.setattr(pub.urllib.request, "urlopen", responses)
    assert pub.remote_files("3.8.0") == {}
    with pytest.raises(pub.urllib.error.HTTPError):
        pub.remote_files("3.8.0")


def test_complete_release_skips_all_uploads(monkeypatch):
    manifest = staged(monkeypatch)
    distributions = [dict(basename=name, **item) for name, item in remote(manifest).items()]
    response = json.dumps({"distributions": distributions}).encode()
    monkeypatch.setattr(pub.urllib.request, "urlopen", lambda *a, **kw: io.BytesIO(response))
    monkeypatch.setattr(subprocess, "run", Mock(side_effect=AssertionError))
    pub.publish(manifest)


def test_empty_runtime_build_requires_installed_proof(monkeypatch, tmp_path, capsys):
    manifest = staged(monkeypatch)
    target = "linux-64"
    record = manifest["files"][target]
    version = Mock(version="3.8.0", buildNumber=0, gitCommit=manifest["sha"], gitDirty=False,
                   buildString="", metadata={"cmake_build_type": "Release"})
    module = Mock(__file__=str(tmp_path / "stipy.so"))
    module.getSTILibraryVersion.return_value = version
    for name in ("stipy", "stipy.stidevicepy.stidevicepy", "stipy.stipy"):
        monkeypatch.setitem(sys.modules, name, module)
    monkeypatch.setattr(sys, "prefix", str(tmp_path))
    monkeypatch.setattr(pub.platform, "machine", lambda: "x86_64")
    meta = tmp_path / "conda-meta" / (Path(record["name"]).stem + ".json")
    meta.parent.mkdir()
    installed = dict(name="stipy", version="3.8.0", build_number=0, subdir=target,
                     build=record["build"], sha256=record["sha256"], fn=record["name"])
    meta.write_text(json.dumps(installed))
    pub.smoke(manifest, target)
    assert "empty runtime buildString" in capsys.readouterr().out
    for field in installed:
        meta.write_text(json.dumps({**installed, field: "wrong"}))
        with pytest.raises(ValueError, match="Installed package"):
            pub.smoke(manifest, target)
    meta.write_text(json.dumps(installed))
    version.buildString = "release_py313h0000000_0"
    with pytest.raises(ValueError, match="Installed library"):
        pub.smoke(manifest, target)
