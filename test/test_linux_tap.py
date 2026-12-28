#!/usr/bin/env python3
"""Run with root privileges after building GXemul; uses isolated namespaces."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time


ROOT = Path(__file__).resolve().parent.parent
GXEMUL = ROOT / "gxemul"
KERNEL = ROOT / "test" / "FileLoader_ELF_MIPS"


def command(*args):
    subprocess.run(args, check=True, stdout=subprocess.DEVNULL)


def carrier(name):
    return (Path("/sys/class/net") / name / "carrier").read_text().strip()


def wait_for(predicate, process=None):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        if predicate():
            return
        if process is not None and process.poll() is not None:
            raise AssertionError(f"GXemul exited with status {process.returncode}")
        time.sleep(0.05)
    raise AssertionError("timed out waiting for TAP state")


def run_attached(args, name):
    assert carrier(name) == "0"
    with tempfile.TemporaryFile() as output:
        process = subprocess.Popen(
            [str(GXEMUL), *args],
            stdin=subprocess.PIPE, stdout=output, stderr=output,
        )
        try:
            wait_for(lambda: carrier(name) == "1", process)
            descriptors = Path(f"/proc/{process.pid}/fd")
            assert any(
                os.readlink(fd) == "/dev/net/tun" for fd in descriptors.iterdir()
            ), "TAP carrier is up without an attached tun descriptor"
            for fd in descriptors.iterdir():
                if os.readlink(fd) == "/dev/net/tun":
                    info = Path(f"/proc/{process.pid}/fdinfo/{fd.name}").read_text()
                    flags = next(line for line in info.splitlines()
                                 if line.startswith("flags:"))
                    assert int(flags.split()[1], 8) & os.O_NONBLOCK
                    break
        except Exception:
            output.seek(0)
            print(output.read().decode(errors="replace"), file=sys.stderr)
            raise
        finally:
            process.kill()
            process.wait(timeout=5)
        wait_for(lambda: carrier(name) == "0")


def expect_failure(name, expected):
    result = subprocess.run(
        [str(GXEMUL), "-e", "3max", "-L", name, "-V", str(KERNEL)],
        stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, timeout=10,
    )
    assert result.returncode != 0, result.stdout
    assert expected in result.stdout, result.stdout
    assert carrier(name) == "0"


def check_pcap_fallback():
    command("ip", "link", "add", "veth0", "type", "veth", "peer", "name",
            "veth1")
    command("ip", "link", "set", "veth0", "up")
    command("ip", "link", "set", "veth1", "up")
    with tempfile.TemporaryFile() as output:
        process = subprocess.Popen(
            [str(GXEMUL), "-e", "3max", "-L", "veth0", "-V", str(KERNEL)],
            stdin=subprocess.PIPE, stdout=output, stderr=output,
        )
        try:
            time.sleep(1)
            assert process.poll() is None, "libpcap interface failed to start"
            descriptors = Path(f"/proc/{process.pid}/fd")
            assert all(os.readlink(fd) != "/dev/net/tun"
                       for fd in descriptors.iterdir())
        except Exception:
            output.seek(0)
            print(output.read().decode(errors="replace"), file=sys.stderr)
            raise
        finally:
            if process.poll() is None:
                process.kill()
            process.wait(timeout=5)


def main():
    if "--inside" not in sys.argv:
        os.execvp("unshare", ["unshare", "--net", "--mount",
                              sys.executable, __file__, "--inside"])

    command("mount", "--make-rprivate", "/")
    command("mount", "-t", "sysfs", "sysfs", "/sys")
    command("ip", "tuntap", "add", "dev", "taptest", "mode", "tap")
    command("ip", "link", "set", "taptest", "up")
    cli = ["-e", "3max", "-L", "taptest", "-V", str(KERNEL)]
    run_attached(cli, "taptest")
    run_attached(["-e", "3max", "-L", "1", "-V", str(KERNEL)], "taptest")

    # Recent kernels let everybody attach to an interface without an owner, so
    # this one belongs to root.
    command("ip", "tuntap", "add", "dev", "taproot", "mode", "tap", "user",
            "0")
    command("ip", "link", "set", "taproot", "up")

    def unprivileged():
        os.setgroups([])
        os.setgid(65534)
        os.setuid(65534)

    with tempfile.TemporaryDirectory() as directory:
        os.chmod(directory, 0o755)
        executable = shutil.copy(GXEMUL, directory)
        kernel = shutil.copy(KERNEL, directory)
        denied = subprocess.run(
            [executable, "-e", "3max", "-L", "taproot", "-V", kernel],
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, text=True, timeout=10,
            preexec_fn=unprivileged,
        )
    assert denied.returncode != 0, denied.stdout
    assert "unable to attach tap interface" in denied.stdout, denied.stdout
    assert carrier("taproot") == "0"

    with tempfile.TemporaryDirectory() as directory:
        config = Path(directory) / "machine.json"
        config.write_text(json.dumps({
            "gxemul": 1,
            "machine": {"type": "decstation", "model": "3max"},
            "boot": {"load": [str(KERNEL)], "start_paused": True},
            "network": {"enabled": True, "type": "bridged",
                        "tapdev": "taptest", "mac": "08:00:2b:00:00:01"},
        }))
        run_attached([str(config)], "taptest")

    command("ip", "tuntap", "add", "dev", "tapmulti", "mode", "tap",
            "multi_queue")
    command("ip", "link", "set", "tapmulti", "up")
    run_attached(["-e", "3max", "-L", "tapmulti", "-V", str(KERNEL)],
                 "tapmulti")

    command("ip", "tuntap", "add", "dev", "tapframes", "mode", "tap")
    command("ip", "link", "set", "tapframes", "up")
    with tempfile.TemporaryDirectory() as directory:
        helper = str(Path(directory) / "tap_frames")
        command("cc", "-ffunction-sections", "-fdata-sections",
                "-I" + str(ROOT / "src" / "include"),
                str(ROOT / "test" / "test_linux_tap_frames.c"),
                str(ROOT / "src" / "net" / "net_tap.c"),
                "-Wl,--gc-sections", "-ldl", "-o", helper)
        command(helper)

    for name, flag in [("tappi", "pi"), ("tapvnet", "vnet_hdr")]:
        command("ip", "tuntap", "add", "dev", name, "mode", "tap", flag)
        command("ip", "link", "set", name, "up")
        expect_failure(name, "packet information and vnet headers disabled")
    check_pcap_fallback()
    print("Linux TAP integration tests passed")


if __name__ == "__main__":
    main()
