"""Single-source environment and toolchain image contracts."""

from __future__ import annotations

import json
import os
import unittest
from unittest import mock

from novakit.core import config
from tests import REPO

BOOTSTRAP = REPO / "bootstrap"
PYTHON_ENV = REPO / "novakit" / "python-env"
CLI_REQUIREMENTS = REPO / "novakit" / "requirements-cli.txt"
IMAGE = REPO / "containers" / "toolchain" / "Dockerfile"
DEVCONTAINER = REPO / ".devcontainer" / "devcontainer.json"


class CommandEnvTests(unittest.TestCase):
    def path_with(self, **env: str) -> list[str]:
        with mock.patch.dict(os.environ, env, clear=True):
            return config.command_env()["PATH"].split(os.pathsep)

    def test_the_named_toolchain_comes_first_and_once(self):
        # A .toolchain of the host's may be mounted beside the image's own: only the named one counts.
        named = "/opt/toolchain/current/bin"
        for path in ("/usr/bin", f"/usr/bin:{named}", f"{named}:/usr/bin"):
            with self.subTest(path=path):
                self.assertEqual(
                    self.path_with(NOVA_TOOLCHAIN_DIR="/opt/toolchain", PATH=path), [named, "/usr/bin"],
                )

    def test_without_a_named_toolchain_the_path_is_left_alone(self):
        self.assertEqual(self.path_with(PATH="/usr/bin:/bin"), ["/usr/bin", "/bin"])


class ToolVersionTests(unittest.TestCase):
    def test_the_image_is_pinned_to_one_base(self):
        # Nothing else fails if this floats: the image would still build,
        # from a different Ubuntu than the one the pins were chosen for.
        self.assertTrue(config.tool_versions())
        self.assertTrue(BOOTSTRAP.stat().st_mode & 0o111)
        self.assertRegex(
            IMAGE.read_text().splitlines()[0],
            r"^FROM ubuntu:26\.04@sha256:[0-9a-f]{64}$",
        )

    def test_the_fetched_toolchain_is_still_checked_against_its_digest(self):
        # The only integrity check on an archive pulled over the network,
        # and the only consumer of the ARM_GNU_SHA256_* pins. Deleting
        # the call would leave those pins validated for shape by
        # config.tool_versions() and used for nothing.
        self.assertIn('verify_sha256 "${TOOLCHAIN_SHA256}" "${archive}"', BOOTSTRAP.read_text())

    def test_python_cli_environment_is_reproducible(self):
        # An unpinned requirement resolves to whatever is newest on the
        # day the image is built, which is how two machines diverge.
        requirements = CLI_REQUIREMENTS.read_text().splitlines()
        self.assertTrue(PYTHON_ENV.stat().st_mode & 0o111)
        self.assertTrue(requirements)
        for requirement in requirements:
            self.assertRegex(requirement, r"^[A-Za-z][A-Za-z0-9-]*==\d+(?:\.\d+)+$")

    def test_devcontainer_builds_the_shared_image(self):
        data = json.loads(
            "\n".join(
                line for line in DEVCONTAINER.read_text().splitlines()
                if not line.lstrip().startswith("//")
            )
        )
        self.assertEqual(
            data["build"]["dockerfile"],
            "../containers/toolchain/Dockerfile",
        )
        self.assertEqual(data["remoteUser"], "nova")
