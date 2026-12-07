import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory


def run(executable, args, expected_code=0, diagnostic=""):
    result = subprocess.run([executable, *args], capture_output=True, text=True, timeout=5)
    if result.returncode != expected_code or diagnostic not in result.stderr:
        raise AssertionError(
            f"{args}: expected exit {expected_code} and stderr containing {diagnostic!r}, "
            f"got exit {result.returncode}, stdout {result.stdout!r}, stderr {result.stderr!r}"
        )
    return result


def main(executable):
    with TemporaryDirectory(prefix="krpc-startup-") as temp:
        root = Path(temp)
        first = root / "first.conf"
        first.write_bytes(
            b"\t# comment\r\n\r\n\t first \t= one \t\r\nfirst=ignored\r\n"
            + b"long=" + b"x" * 4096
            + b"\r\nexpression=left=right\r\nempty=\r\nlast=tail"
        )
        second = root / "second.conf"
        second.write_text("second=two\nrpcserverip=127.0.0.1\n")
        malformed = root / "malformed.conf"
        malformed.write_text("partial=hidden\nsensitive-sample-without-delimiter\n")
        empty_key = root / "empty-key.conf"
        empty_key.write_text("\t = value\n")
        missing = root / "missing.conf"

        run(executable, ["config", first, second, malformed, empty_key, root, missing])
        run(executable, ["application", "-i", second])
        run(executable, ["application"], 1, "A configuration file is required.")
        run(executable, ["application", "-i"], 1, "Missing value for -i.")
        run(executable, ["application", "-q"], 1, "Unknown option.")
        run(executable, ["application", "-i", second, "extra"], 1, "Unexpected positional argument.")
        run(executable, ["application", "-i", missing], 1, "Cannot open configuration file:")
        run(executable, ["application", "-i", root], 1, "Cannot read configuration file:")
        rejected = run(executable, ["application", "-i", malformed], 1,
                       "Invalid configuration entry at line 2")
        if "sensitive-sample-without-delimiter" in rejected.stderr:
            raise AssertionError("Diagnostics disclose malformed configuration content.")
        run(executable, ["application", "-i", empty_key], 1, "Invalid configuration entry at line 1")

    run(executable, ["logging"], diagnostic="krpc startup logger remains active")


if __name__ == "__main__":
    main(sys.argv[1])
