"""Validate immutable STI3 build artifacts and publish only the tested set."""

import base64
import hashlib
import importlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.error
import urllib.request
import zipfile

REPO = "hoganphysics/sti3"
WORKFLOW = ".github/workflows/conda-package.yml"
TARGETS = ("linux-64", "linux-aarch64", "win-64")
FLAVORS = {"Release": ("release", "main"), "RelWithDebInfo": ("rdbg", "dev")}
ROOT = Path(__file__).resolve().parents[2]
PACKAGES = Path("packages")


def require(ok, message):
    if not ok:
        raise ValueError(message)


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def github(path):
    request = urllib.request.Request(f"https://api.github.com/repos/{REPO}/{path}")
    # Artifact downloads redirect to signed storage URLs.
    request.add_unredirected_header("Authorization", "Bearer " + os.environ["GH_TOKEN"])
    return urllib.request.urlopen(request, timeout=120)


def api(path):
    with github(path) as response:
        return json.load(response)


def source(path, sha):
    return base64.b64decode(api(f"contents/{path}?ref={sha}")["content"])


def discover(run_id, version, number, revision):
    require(re.fullmatch("[1-9][0-9]*", run_id) and
            re.fullmatch(r"3\.[0-9]+\.[0-9]+", version) and
            re.fullmatch("0|[1-9][0-9]*", number), "Invalid dispatch inputs")
    run_path = f"actions/runs/{run_id}"
    run = api(run_path)
    sha = run["head_sha"]
    require(run["id"] == int(run_id) and run["repository"]["full_name"] == REPO
            and run["head_repository"]["full_name"] == REPO
            and run["event"] == "workflow_dispatch" and run["head_branch"] == "master"
            and run["status"] == "completed" and run["conclusion"] == "success"
            and run["path"] == WORKFLOW
            and run["workflow_id"] == api("actions/workflows/conda-package.yml")["id"]
            and re.fullmatch("[0-9a-f]{40}", sha) and run["head_commit"]["id"] == sha,
            "Untrusted or unsuccessful source run")
    require(api(f"compare/{sha}...{revision}")["status"] in ("ahead", "identical"),
            "Source is outside publishing master history")
    require(source(WORKFLOW, sha) == (ROOT / WORKFLOW).read_bytes(),
            "Source packaging workflow differs from reviewed workflow")
    info = json.loads(source("sti3_version.json", sha))
    require(type(info["build_number"]) is int and info["version"] == version
            and info["build_number"] == int(number),
            "Source version or build mismatch")
    listing = api(run_path + "/artifacts?per_page=100")
    items = listing["artifacts"]
    require(listing["total_count"] == len(items) == len(TARGETS), "Incomplete artifact set")
    by_name = {item["name"]: item for item in items}
    require(len({item["id"] for item in items}) == len(items), "Duplicate artifact ID")
    kind = next((k for k in FLAVORS if set(by_name) ==
                 {f"stipy-{target}-{k}" for target in TARGETS}), None)
    require(kind and run["display_title"] == f"Conda {kind} package from master",
            "Unexpected artifacts or build type")
    manifest = dict(run=run["id"], sha=sha, version=version, number=int(number),
                    kind=kind, label=FLAVORS[kind][1], files={})
    for target in TARGETS:
        item = by_name[f"stipy-{target}-{kind}"]
        if "workflow_run" in item:
            origin = item["workflow_run"]
            require(origin["id"] == run["id"] and origin["head_sha"] == sha,
                    "Artifact belongs to another run or commit")
        require(item["expired"] is False and type(item["id"]) is int and item["id"] > 0
                and re.fullmatch("sha256:[0-9a-f]{64}", item["digest"]),
                f"Expired or unverifiable artifact for {target}")
        manifest["files"][target] = dict(id=item["id"], artifact=item["digest"])
    return manifest


def index_record(package):
    # Inspect only info/index.json. Never extract archive paths into the workspace.
    with zipfile.ZipFile(package) as archive, tempfile.TemporaryFile() as data:
        names = ["metadata.json", f"info-{package.stem}.tar.zst", f"pkg-{package.stem}.tar.zst"]
        require(sorted(archive.namelist()) == sorted(names) and
                json.loads(archive.read(names[0]))["conda_pkg_format_version"] == 2,
                "Invalid Conda container")
        subprocess.run(["zstd", "-dc"], input=archive.read(names[1]), stdout=data, check=True)
        data.seek(0)
        with tarfile.open(fileobj=data) as info:
            entries = [m for m in info if m.name == "info/index.json"]
            require(len(entries) == 1 and entries[0].isfile(), "Invalid package index")
            return json.load(info.extractfile(entries[0]))


def fetch(manifest, target, inspect=False):
    record = manifest["files"][target]
    directory = PACKAGES / target
    directory.mkdir(parents=True)
    with tempfile.TemporaryDirectory() as temp:
        path = Path(temp) / "artifact.zip"
        with github(f"actions/artifacts/{record['id']}/zip") as response, path.open("wb") as out:
            shutil.copyfileobj(response, out)
        require("sha256:" + digest(path) == record["artifact"], "Artifact digest mismatch")
        with zipfile.ZipFile(path) as archive:
            name, = archive.namelist()
            flavor = FLAVORS[manifest["kind"]][0]
            version, number = manifest["version"], manifest["number"]
            build = rf"{flavor}_py3[0-9]+h[0-9a-f]{{7}}_{number}"
            match = re.fullmatch(rf"stipy-{re.escape(version)}-({build})\.conda", name)
            require(match, f"Unexpected package filename for {target}")
            package = directory / name
            with archive.open(name) as stream, package.open("xb") as out:
                shutil.copyfileobj(stream, out)
    if inspect:
        index = index_record(package)
        expected = dict(name="stipy", subdir=target, version=version,
                        build_number=number, build=match[1])
        require(type(index["build_number"]) is int
                and all(index[key] == value for key, value in expected.items())
                and isinstance(index["depends"], list) and "python" in
                {dep.split()[0] for dep in index["depends"]}, "Package metadata mismatch")
        record.update(name=name, sha256=digest(package), build=match[1],
                      depends=index["depends"], constrains=index.get("constrains", []))
    else:
        require(name == record["name"] and digest(package) == record["sha256"],
                "Package differs from manifest")
    return package


def install(manifest, target):
    record = manifest["files"][target]
    package = PACKAGES / target / record["name"]
    require(digest(package) == record["sha256"], "Native package changed")
    # A local channel lets the solver install runtime dependencies in the same
    # transaction. Installing a .conda path directly implies --no-deps.
    index = dict(name="stipy", version=manifest["version"], subdir=target,
                 build_number=manifest["number"], build=record["build"],
                 depends=record["depends"], constrains=record["constrains"],
                 sha256=record["sha256"], size=package.stat().st_size)
    for subdir in (target, "noarch"):
        directory = PACKAGES / subdir
        directory.mkdir(exist_ok=True)
        repodata = {"info": {"subdir": subdir}, "packages": {},
                    "packages.conda": {package.name: index} if subdir == target else {}}
        (directory / "repodata.json").write_text(json.dumps(repodata))
    prefix = Path(os.environ["RUNNER_TEMP"]) / "stipy-smoke"
    channel = PACKAGES.resolve().as_uri()
    python_digits = re.search(r"_py(3[0-9]+)h", record["build"])[1]
    conda = shutil.which("conda") or "conda"
    subprocess.run([conda, "create", "-y", "-p", str(prefix), "--override-channels",
                    "-c", channel, "-c", "conda-forge", "--strict-channel-priority",
                    "--repodata-fn", "repodata.json",
                    f"python=3.{python_digits[1:]}", f"stipy={manifest['version']}={record['build']}"], check=True)
    subprocess.run([conda, "run", "-p", str(prefix), "python", "-I",
                    str(Path(__file__).resolve()), "smoke", target], check=True)


def smoke(manifest, target):
    import stipy
    native = importlib.import_module("stipy.stidevicepy.stidevicepy")

    arch = {"linux-64": "x86_64", "linux-aarch64": "aarch64", "win-64": "amd64"}
    require(platform.machine().lower() == arch[target], "Wrong native runner")
    prefix = Path(sys.prefix).resolve()
    for module in (stipy, native, importlib.import_module("stipy.stipy")):
        require(Path(module.__file__).resolve().is_relative_to(prefix), "Import outside prefix")
    record = manifest["files"][target]
    installed = json.loads((prefix / "conda-meta" / (Path(record["name"]).stem + ".json")).read_text())
    expected = dict(name="stipy", version=manifest["version"], build_number=manifest["number"],
                    subdir=target, build=record["build"], sha256=record["sha256"], fn=record["name"])
    require(type(installed.get("build_number")) is int
            and all(installed.get(key) == value for key, value in expected.items()),
            "Installed package metadata or hash mismatch")
    v = stipy.getSTILibraryVersion()
    print(target, v, record["sha256"])
    validate_library(v, manifest, record)


def validate_library(v, manifest, record):
    require(v.version == manifest["version"] and v.buildNumber == manifest["number"]
            and v.buildString in ("", record["build"]) and v.gitCommit == manifest["sha"]
            and not v.gitDirty and v.metadata["cmake_build_type"] == manifest["kind"],
            "Installed library differs from source or build")
    if v.buildString == "":
        # CMake clears conda-build's placeholder during compilation.
        print("WARNING: empty runtime buildString. Verified filename, archive index,"
              " conda-meta and SHA-256 for", record["build"])


def remote_files(version):
    url = f"https://api.anaconda.org/release/hoganlab/stipy/{version}"
    try:
        with urllib.request.urlopen(url, timeout=60) as response:
            distributions = json.load(response)["distributions"]
    except urllib.error.HTTPError as error:
        if error.code == 404:
            return {}
        raise
    require(isinstance(distributions, list), "Invalid release response")
    files = {item["basename"]: item for item in distributions}
    require(len(files) == len(distributions), "Duplicate remote filename")
    return files


def preflight(manifest):
    remote = remote_files(manifest["version"])
    missing = []
    for target in TARGETS:
        record = manifest["files"][target]
        path = f"{target}/{record['name']}"
        if path not in remote:
            missing.append(PACKAGES / path)
            continue
        item = remote[path]
        require(item["sha256"] == record["sha256"] and item["labels"] == [manifest["label"]],
                f"Conflicting remote digest or labels for {path}")
        print("Verified", path, record["sha256"], item["labels"])
    return missing


def publish(manifest):
    for target in TARGETS:
        record = manifest["files"][target]
        require(digest(PACKAGES / target / record["name"]) == record["sha256"],
                "Staged file changed")
    missing = preflight(manifest)
    require(os.environ.get("BINSTAR_API_TOKEN"), "Production token unavailable")
    for package in missing:
        # Default client behavior rejects collisions. Never force, skip or relabel.
        subprocess.run(["anaconda", "upload", "--user", "hoganlab", "--label",
                        manifest["label"], str(package)], check=True, stdin=subprocess.DEVNULL)
    require(not preflight(manifest), "Remote verification incomplete")


def main():
    command = sys.argv[1]
    if command == "validate":
        manifest = discover(os.environ["SOURCE_RUN"], os.environ["VERSION"],
                            os.environ["BUILD_NUMBER"], os.environ["GITHUB_SHA"])
        for target in TARGETS:
            fetch(manifest, target, inspect=True)
        encoded = json.dumps(manifest, sort_keys=True, separators=(",", ":"))
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a") as summary:
            print("## Validated Conda manifest", "~~~json", json.dumps(manifest, indent=2),
                  "~~~", "Manifest SHA-256", hashlib.sha256(encoded.encode()).hexdigest(),
                  sep="\n", file=summary)
        with open(os.environ["GITHUB_OUTPUT"], "a") as output:
            print("manifest=" + encoded, file=output)
    else:
        manifest = json.loads(os.environ["MANIFEST"])
        if command == "download":
            fetch(manifest, sys.argv[2])
        elif command == "stage":
            for target in TARGETS:
                fetch(manifest, target)
        elif command == "upload":
            publish(manifest)
        elif command == "plan":
            for path in preflight(manifest):
                print("Would upload", path, "to hoganlab/stipy", manifest["label"])
        else:
            {"install": install, "smoke": smoke}[command](manifest, sys.argv[2])


if __name__ == "__main__":
    main()
