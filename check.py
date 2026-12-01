"""Check the real SquashFS pack and inspect paths and rejected manifests."""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

tool = Path(sys.argv[1]).resolve()
valid = '''; The launcher metadata is data.
(gem
  (format 1)
  (id "org.quartz.sample")
  (version "0.1.0")
  (name "Sample")
  (entry "main" "bin/sample")
  (entry "helper" "bin/helper"))
'''


def invoke(*args, success=True, env=None):
    result = subprocess.run([tool, *args], capture_output=True, timeout=30, env=env)
    assert (result.returncode == 0) == success, (args, result)
    return result


with tempfile.TemporaryDirectory() as temporary:
    root = Path(temporary)
    source = root / "App Source"
    binaries = source / "bin"
    binaries.mkdir(parents=True)
    manifest = source / "gem.scm"
    manifest.write_text(valid)
    executable = binaries / "sample"
    executable.write_bytes(b"#!/bin/sh\nprintf 'hello\n'\n")
    executable.chmod(0o755)
    helper = binaries / "helper"
    helper.write_bytes(b"#!/bin/sh\nexit 0\n")
    helper.chmod(0o755)
    bundle = root / "example.gem"
    invoke("pack", source, bundle)
    assert bundle.read_bytes()[:4] == b"hsqs"
    expected = (
        b"format: 1\nid: org.quartz.sample\nversion: 0.1.0\nname: Sample\n"
        b"entry: main bin/sample\nentry: helper bin/helper\n"
    )
    assert invoke("inspect", bundle).stdout == expected
    assert subprocess.check_output(
        ["unsquashfs", "-cat", bundle, "bin/sample"], timeout=30
    ) == executable.read_bytes()
    before = bundle.read_bytes()
    invoke("pack", source, bundle, success=False)
    assert bundle.read_bytes() == before
    invoke("pack", source, source / "inside.gem", success=False)
    invoke("pack", source, root / "wrong.extension", success=False)

    os.mkfifo(root / "pipe.gem")
    invoke("inspect", root / "pipe.gem", success=False)
    corrupt = root / "corrupt.gem"
    corrupt.write_bytes(b"not a gem")
    invoke("inspect", corrupt, success=False)
    truncated = root / "truncated.gem"
    truncated.write_bytes(before[:32])
    invoke("inspect", truncated, success=False)

    rejected = root / "rejected.gem"
    for bad_manifest in (
        valid.replace("(format 1)", "(format 2)"),
        valid.replace("(format 1)", ""),
        valid.replace('  (name "Sample")', '  (name "Sample") (name "Duplicate")'),
        valid.replace('  (name "Sample")', '  (name (system "touch escaped"))'),
        valid.replace("bin/sample", "../sample"),
        valid.replace("bin/sample", "bin//sample"),
        valid.replace('entry "helper"', 'entry "main"'),
        valid + "(extra)",
        valid + ";" + ("x" * 16384),
        valid + "\0",
    ):
        manifest.write_text(bad_manifest)
        invoke("pack", source, rejected, success=False)
        assert not rejected.exists()

    manifest.write_text(valid)
    executable.chmod(0o644)
    invoke("pack", source, rejected, success=False)
    executable.unlink()
    executable.symlink_to("helper")
    invoke("pack", source, rejected, success=False)
    assert not list(root.glob("*.tmp.*"))

    # An external tool can wrap arbitrary bytes, so inspect must parse independently.
    manifest.write_text('(gem (format 1) (name (system "false")))')
    malicious = root / "invalid-manifest.gem"
    subprocess.run(
        ["mksquashfs", source, malicious, "-comp", "zstd", "-noappend", "-processors", "1"],
        check=True, capture_output=True, timeout=30,
    )
    invoke("inspect", malicious, success=False)

    manifest.write_text(valid)
    executable.unlink()
    executable.write_bytes(helper.read_bytes())
    executable.chmod(0o755)
    built = root / "built.gem"
    install_command = 'mkdir -p "$DESTDIR/bin" && cp -p bin/sample bin/helper "$DESTDIR/bin/"'
    invoke("build", source, built, "--", "sh", "-c", install_command)
    assert invoke("inspect", built).stdout == expected
    invoke("build", source, built, "--", "sh", "-c", "touch unexpected", success=False)
    assert not (source / "unexpected").exists()
    invoke("build", source, rejected, "--", "sh", "-c", "exit 14", success=False)
    assert not rejected.exists()

    home = root / "home"
    home.mkdir()
    applications = home / "Applications"
    registration = home / ".local/state/quartz/gem-registrations"
    empty_registry = b"quartz-gems-v1\n"
    actions = home / "actions"
    chooser = home / "chooser"
    chooser.write_text('#!/bin/sh\nprintf "prompt:%s\\n" "$1" >> "$ACTIONS"\nexit "$CHOICE"\n')
    runner = home / "runner"
    runner.write_text(
        '#!/bin/sh\nprintf "run:%s %s %s\\n" "$1" "$2" "$3" >> "$ACTIONS"\n'
    )
    chooser.chmod(0o755)
    runner.chmod(0o755)
    environment = dict(os.environ, HOME=str(home), XDG_STATE_HOME="",
                       QUARTZ_GEM_PROMPT=str(chooser), QUARTZ_GEM_RUNNER=str(runner),
                       ACTIONS=str(actions), CHOICE="0")
    invoke("open", bundle, env=environment)
    invoke("open", bundle, env=environment)
    assert actions.read_text().count("prompt:") == 2
    assert not list(applications.iterdir())
    invoke("open", bundle, env=dict(environment, CHOICE="2"))
    assert actions.read_text().count("run:") == 2
    installed = applications / "Dropped Console.gem"
    shutil.copyfile(bundle, installed)
    invoke("rescan", env=environment)
    assert registration.read_bytes().split(b"\0") == [
        empty_registry + b"org.quartz.sample", b"0.1.0", b"Sample", os.fsencode(installed), b""
    ]
    assert not (home / ".local/share/applications").exists()
    invoke("open", installed, env=environment)
    invoke("open", bundle, env=environment)
    invoke("launch-id", "org.quartz.sample", env=environment)
    log = actions.read_text()
    assert log.count("prompt:") == 3
    assert log.count(f"run:{installed} org.quartz.sample bin/sample\n") == 3
    duplicate = applications / "Duplicate.gem"
    shutil.copyfile(bundle, duplicate)
    invoke("rescan", env=environment)
    assert registration.read_bytes() == empty_registry
    invoke("open", installed, env=environment, success=False)
    duplicate.unlink()
    invoke("rescan", env=environment)
    assert registration.exists()
    invoke("install", built, env=environment, success=False)
    installed.unlink()
    invoke("rescan", env=environment)
    assert registration.read_bytes() == empty_registry
    invoke("open", bundle, env=dict(environment, CHOICE="1"))
    canonical = applications / "org.quartz.sample.gem"
    assert canonical.read_bytes() == bundle.read_bytes() and registration.exists()
    invoke("install", bundle, env=environment)
    assert len(list(applications.iterdir())) == 1

print("gem pack, build, and registration checks passed")
