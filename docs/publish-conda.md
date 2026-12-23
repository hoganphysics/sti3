# Publish Conda packages

The manual **Publish Conda packages** workflow on `hoganphysics/sti3` reuses one
successful **Conda package** dispatch on `master`. It never rebuilds STI3.
Release packages go to `hoganlab/stipy` on `main`. RelWithDebInfo packages go
to the same package on `dev`. The build workflow remains independent.

## Owner setup

* Protect `master` and review changes to both workflows and the publication
  script. Allow the pinned actions, read access to contents and Actions,
  GitHub-hosted Ubuntu x64, Ubuntu ARM64 and Windows 2022 runners, and access
  to conda-forge and the public Anaconda API.
* Dry runs need no Anaconda secret. Before allowing production, create the
  GitHub environment **anaconda-production**, restrict deployments to the
  `master` branch, require an independent reviewer, prevent self-review and
  disable bypass. Verify that GitHub actually enforces these rules. Naming an
  environment in YAML alone does not require approval.
* Only after protection is active, add **ANACONDA_API_TOKEN** as an environment
  secret with the minimum upload rights for `hoganlab/stipy`. Keep it out of
  repository and organization secrets. Only the upload step passes it to
  anaconda-client as `BINSTAR_API_TOKEN`. The package must be publicly readable.

## Run 13 dry run

1. Inspect [Conda package run 13](https://github.com/hoganphysics/sti3/actions/runs/51425716440).
   Confirm its source commit and three unexpired artifacts. The build workflow
   retains artifacts for 14 days. Missing or expired files require a separately
   authorized source run and a new run ID.
2. Open **Actions → Publish Conda packages → Run workflow**. Select `master`,
   enter `51425716440` for the source run ID, `3.8.0` for the expected version
   and `0` for the expected build number. Leave **Validate and report only**
   checked.
3. Check the validation summary for the source SHA, build type, label,
   artifact IDs, archive digests and individual package SHA-256 values. The
   manifest digest covers the sorted, compact JSON without a trailing newline.
   The source must be an ancestor of the publishing revision or that revision
   itself, with the same reviewed `conda-package.yml` and matching version file.
4. Require successful native jobs for `linux-64`, `linux-aarch64` and `win-64`.
   Each creates a fresh prefix from the verified local package and conda-forge
   dependencies, checks the installed hash and imports STIPy in isolated Python.
   `getSTILibraryVersion()` must report the full source SHA, clean tree,
   expected version, build number and CMake build type. The full build string
   must agree across filename, archive index and installed `conda-meta`.
   CMake clears the placeholder used by some Conda builds. An empty runtime
   `buildString` therefore produces a warning after the metadata and hash
   checks pass. Any nonempty mismatch fails.
5. Review the public file check in **plan**. Confirm **publish** was skipped.
   Save the summary for comparison with any production request.

## Approval and recovery

For an authorized publication, repeat the dispatch with the same inputs and
clear **Validate and report only**. Compare the new manifest digest with the
dry run and check the source SHA and target label before approving the pending
deployment. A fresh runner downloads the original artifacts by ID, verifies
both layers of hashes and checks the complete destination set again.

Dispatches share one concurrency group. Avoid queuing multiple requests.
Uploads are sequential and can partially succeed. The client runs without
overwrite flags. A matching SHA-256 and exactly the intended label allow a
file to be skipped. A conflict, unavailable digest or unexpected label
requires owner investigation. The final check reads the public release again.
If visibility lags or a job stops, inspect the public files and repeat the dry
run before requesting another approval. Never force an upload or change a
label to bypass a failed check.

## Offline regression tests

With Python 3.11 or newer, pytest, PyYAML and the `zstd` executable available,
run from the repository root.

```sh
python -B -m pytest -p no:cacheprovider .github/scripts/test_publish_conda.py
```

The tests use synthetic archives and mock API responses. They do not exercise
GitHub environment rules, hosted runner images or the live Anaconda service.
