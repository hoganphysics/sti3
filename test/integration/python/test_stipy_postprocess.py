"""Post-processing declaration metadata stays separate from callback options."""


def test_repeated_postprocess_labels_and_options(stipy_modules):
    stipy, _ = stipy_modules
    target = stipy.postTarget("Analysis", "fit")
    options = {"roi": [1, 2], "scale": 0.125, "key": "callback option"}

    def shotmaker():
        stipy.postProcess(target, options, key="same")
        stipy.postProcess(target, options, key="same")

    shot = stipy.makeshot(shotmaker)
    shot.postProcess(target, options)
    group = shot.rootgroup()
    group.postProcess(target, options, key="last")
    requests = group.postProcessRequests()
    assert [r.key for r in requests] == ["same", "same", "", "last"]
    assert all(r.options() == options for r in requests)
    assert all(r.ordinal is None and not r.requestId for r in requests)
