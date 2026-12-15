"""Local shot construction with fully qualified variable overrides."""

import pytest

from sti_testnet.devices import make_server_spec
from sti_testnet.topology import InProcessTopology
from sti_testnet.waits import wait_for_device_ids


MS = 1_000_000.0
LOAD = "BlueMOT/dtBlueMOTLoad"
NESTED = "Other/Stage/dtBlueMOTLoad"


def _timing():
    from stipy import setvar, var

    setvar("dtBlueMOTLoad", 1 * MS)
    setvar("dtBlueMOTLoad", 700 * MS, group="BlueMOT")
    setvar("dtBlueMOTLoad", 2 * MS, group="Other/Stage")
    setvar("imageTime", var(LOAD) + 10 * MS, group="Imaging")


def _times(shot):
    root = shot.rootgroup()
    paths = ("dtBlueMOTLoad", LOAD, NESTED, "Imaging/imageTime")
    return tuple(root.var(path) / MS for path in paths)


@pytest.mark.parametrize("parsed", [False, True], ids=["dict", "parsed-vars"])
def test_mixed_overrides_keep_same_named_variables_distinct(stipy_modules, parsed):
    stipy, _ = stipy_modules
    overrides = {"dtBlueMOTLoad": 5 * MS, LOAD: 250 * MS, NESTED: 15 * MS}
    if parsed:
        group = stipy.RawEventGroup()
        for name, value in overrides.items():
            group.bindvar(name, value)
        overrides = (
            group.overwrittenVars()
            | group.group("BlueMOT").overwrittenVars()
            | group.group("Other/Stage").overwrittenVars()
        )

    shot = stipy.makeshot(_timing, vars=overrides)
    assert _times(shot) == (5, 250, 15, 260)
    assert len(shot.rootgroup().overwrittenVars()) == 1
    assert _times(stipy.makeshot(_timing, vars={LOAD: 300 * MS})) == (1, 300, 2, 310)
    assert _times(stipy.makeshot(_timing)) == (1, 700, 2, 710)


@pytest.mark.integration
@pytest.mark.requires_nameservice
def test_server_builds_independent_sequence_rows_from_file(
    stipy_modules, sti_nameservice_address, tmp_path
):
    stipy, _ = stipy_modules
    source = tmp_path / "timing.py"
    source.write_text(
        "from stipy import setvar, var\n"
        "setvar('dtBlueMOTLoad', 700e6, group='BlueMOT')\n"
        "setvar('imageTime', var('BlueMOT/dtBlueMOTLoad') + 10e6, group='Imaging')\n",
        encoding="utf-8",
    )
    sequence = stipy.makesequence(str(source), [{LOAD: 250 * MS}, {LOAD: 300 * MS}, {}])
    entries = list(sequence.sequenceTable.values())

    spec = make_server_spec(name="Grouped Overrides", address="localhost", module=72)
    with InProcessTopology(sti_nameservice_address, spec, []) as topology:
        wait_for_device_ids(topology.hub, [spec.device_id()], timeout_s=5.0, diagnostics=topology.diagnostics)
        server = topology.connect_stipy()
        assert server is not None, topology.summary()
        times = []
        for entry in entries:
            shot = server.makeshot(sequence.shotmaker, entry.overwritten, stipy.ShotType.SequenceEntry)
            root = shot.rootgroup()
            times.append((root.var(LOAD) / MS, root.var("Imaging/imageTime") / MS))
        assert times == [(250, 260), (300, 310), (700, 710)]
        assert not entries[-1].overwritten


def test_sequence_repeats_are_metadata(stipy_modules):
    stipy, _ = stipy_modules
    assert stipy.Sequence().repeats == 0
    assert stipy.STIPySequence(_timing).repeats == 0
    plan = stipy.STIPySequence(_timing, [{}])
    assert plan.repeats == 0
    for extra in (1, 0):
        plan.repeats = extra
        assert plan.repeats == extra
        assert len(plan.sequenceTable) == 1
