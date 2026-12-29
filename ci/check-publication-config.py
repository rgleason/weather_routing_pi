#!/usr/bin/env python3
"""Check release graph invariants after parsing YAML aliases."""
from pathlib import Path
import yaml


def check(path):
    config = yaml.safe_load(path.read_text())
    defaults = {name: value["default"] for name, value in config["parameters"].items()}
    assert (defaults["build_xweather_identity"], defaults["publication_channel"]) in {
        (False, "production"), (True, "xweather-alpha")}
    assert defaults["run_workflow_deploy"] is False
    assert defaults["run_catalogue_pr"] is False
    assert defaults["catalogue_phase"] == "upstream"
    assert defaults["catalogue_auto_pr"] == "off"
    assert defaults["catalogue_fork"].lower() != "opencpn/plugins"
    windows = config["jobs"]["windows-x64"]
    assert windows["environment"]["WEATHER_ROUTING_WINDOWS_WX_VERSION"] == "3.4.0"
    assert set(windows["parameters"]) == {"api_headers"}
    assert windows["parameters"]["api_headers"]["default"] == "1.21"
    matrices = {"validate", "validate_windows_only", "build_and_publish_reviewed"}
    for name, workflow in config["workflows"].items():
        variants = [entry["windows-x64"] for entry in workflow["jobs"]
                    if isinstance(entry, dict) and "windows-x64" in entry]
        assert len(variants) == (2 if name in matrices else 0), name
        if variants:
            assert {(v.get("name", "windows-x64"), v.get("api_headers", "1.21"))
                    for v in variants} == {("windows-x64", "1.21"), ("windows-x64-api122", "1.22")}
    master_only = 'pipeline.git.branch == "master"'
    for name in ("validate", "build_and_publish_reviewed", "publish_validated_artifacts"):
        workflow = config["workflows"][name]
        jobs = {}
        for entry in workflow["jobs"]:
            if isinstance(entry, str):
                jobs[entry] = {}
            else:
                job, options = next(iter(entry.items()))
                jobs[options.get("name", job)] = dict(options, job=job)
        # The catalogue is checked before the approval too, without a token,
        # so a catalogue problem stops the release before the upload.
        assert jobs["catalogue-precheck"]["requires"] == ["stage-publication"]
        assert "context" not in jobs["catalogue-precheck"]
        assert jobs["hold-for-publication-approval"]["requires"] == [
            "stage-publication", "catalogue-precheck"]
        assert jobs["publish-reviewed"]["requires"] == ["hold-for-publication-approval"]
        assert "context" in jobs["publish-reviewed"]
        assert "context" not in jobs["stage-publication"]
        # Phase 1 always follows a publish and never sees a GitHub token.
        assert jobs["catalogue-pr-dry-run"]["requires"] == ["publish-reviewed"]
        assert "context" not in jobs["catalogue-pr-dry-run"]
        # Single-trigger mode: skipped unless explicitly enabled, and only
        # after the Cloudsmith publish and dry run have both succeeded.
        # On master's validate run the one publication approval also covers
        # the upstream PR; the manual deploys keep it opt-in.
        if name == "validate":
            phase, auto_filter = "upstream", master_only
        else:
            phase = "<< pipeline.parameters.catalogue_auto_pr >>"
            auto_filter = 'pipeline.parameters.catalogue_auto_pr != "off"'
        assert jobs["catalogue-pr-auto"] == {
            "job": "catalogue-pr-push", "name": "catalogue-pr-auto",
            "phase": phase,
            "context": "opencpn-plugins-pr", "requires": ["catalogue-pr-dry-run"],
            "filters": auto_filter}
        if name == "validate":
            # The release tail of an ordinary push runs on master only, and
            # stages only after both full API matrices and the contracts pass.
            for job in ("publication-preflight", "stage-publication", "catalogue-precheck",
                        "hold-for-publication-approval", "publish-reviewed",
                        "catalogue-pr-dry-run"):
                assert jobs[job]["filters"] == master_only, job
            builds = {job for job, options in jobs.items() if options.get("job") in (
                "linux-catalogue", "flatpak", "windows-x86", "windows-x64",
                "macos-universal", "android-arm64")}
            assert len(builds) == 22
            assert set(jobs["stage-publication"]["requires"]) == builds | {
                "publication-contracts", "publication-preflight"}
        elif name == "build_and_publish_reviewed":
            builds = {job for job, options in jobs.items() if options.get("job") in (
                "linux-catalogue", "flatpak", "windows-x86", "windows-x64",
                "macos-universal", "android-arm64")}
            assert len(builds) == 22
            assert set(jobs["stage-publication"]["requires"]) == builds
            assert all(jobs[job]["requires"] == ["publication-preflight"] for job in builds)
        else:
            assert set(jobs) == {"publication-preflight", "stage-publication", "catalogue-precheck",
                                 "hold-for-publication-approval", "publish-reviewed",
                                 "catalogue-pr-dry-run", "catalogue-pr-auto"}
    # Phases 2/3 run only in their own explicitly triggered workflow, and only
    # the post-approval push job holds the GitHub token context.
    for name, workflow in config["workflows"].items():
        if name == "publish_catalogue_pr":
            assert "<< pipeline.parameters.run_catalogue_pr >>" in workflow["when"]["and"]
        else:
            assert {"not": "<< pipeline.parameters.run_catalogue_pr >>"} in workflow["when"]["and"]
    catalogue = {}
    for entry in config["workflows"]["publish_catalogue_pr"]["jobs"]:
        job, options = (entry, {}) if isinstance(entry, str) else next(iter(entry.items()))
        catalogue[job] = options
    assert set(catalogue) == {"catalogue-pr-review", "hold-for-catalogue-pr-approval", "catalogue-pr-push"}
    assert "context" not in catalogue["catalogue-pr-review"]
    assert catalogue["hold-for-catalogue-pr-approval"] == {
        "type": "approval", "requires": ["catalogue-pr-review"]}
    assert catalogue["catalogue-pr-push"] == {
        "phase": "<< pipeline.parameters.catalogue_phase >>",
        "context": "opencpn-plugins-pr", "requires": ["hold-for-catalogue-pr-approval"]}
    assert "context" not in config["jobs"]["publication-preflight"]
    assert "context" not in config["jobs"]["stage-publication"]
    assert "context" not in config["jobs"]["catalogue-precheck"]
    # The precheck must not replace the reviewed dry run the PR push compares to.
    assert not any("persist_to_workspace" in step for step in config["jobs"]["catalogue-precheck"]["steps"]
                   if isinstance(step, dict))
    print("Publication identity, wxWidgets 3.4 x64 catalogue, both API matrices, approval and catalogue PR gates verified")


if __name__ == "__main__":
    check(Path(".circleci/config.yml"))
