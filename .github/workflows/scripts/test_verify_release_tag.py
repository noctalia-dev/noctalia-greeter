from __future__ import annotations

import unittest
from unittest import mock

from verify_release_tag import VerificationError, project_version


class ProjectVersionTests(unittest.TestCase):
    def project(self, version: str) -> str:
        return f"project('noctalia-greeter', ['c', 'cpp'],\n  version: {version},\n)\n"

    def test_reads_version_file(self) -> None:
        for contents in ("1.7.2", "1.7.2\n", "1.8.0-rc1\n"):
            with self.subTest(contents=contents):
                read_version = mock.Mock(return_value=contents)
                self.assertEqual(
                    project_version(self.project("files('VERSION')"), read_version),
                    contents.removesuffix("\n"),
                )
                read_version.assert_called_once_with()

    def test_legacy_version_does_not_read_version_file(self) -> None:
        read_version = mock.Mock(side_effect=FileNotFoundError)
        self.assertEqual(project_version(self.project("'1.7.2'"), read_version), "1.7.2")
        read_version.assert_not_called()

    def test_rejects_malformed_version_file(self) -> None:
        for contents in ("", "\n", "1.7.2\n\n", "1.7.2\n1.7.3\n", " 1.7.2\n", "1.7.2 \n", "1.7.2 bad\n"):
            with self.subTest(contents=contents), self.assertRaises(VerificationError):
                project_version(self.project("files('VERSION')"), lambda: contents)

    def test_requires_version_file_without_literal_fallback(self) -> None:
        with self.assertRaises(VerificationError):
            project_version(self.project("files('VERSION')"))
        with self.assertRaises(FileNotFoundError):
            project_version(self.project("files('VERSION')"), mock.Mock(side_effect=FileNotFoundError))

    def test_rejects_other_expressions_and_version_outside_project(self) -> None:
        for source in (
            self.project("files('OTHER_VERSION')"),
            self.project("run_command('echo', '1.7.2')"),
            "project('noctalia-greeter', ['c', 'cpp'],\n)\nversion: '1.7.2',\n",
            self.project("'1.7.2'").replace("\n)", "\n  version: files('VERSION'),\n)"),
        ):
            with self.subTest(source=source), self.assertRaises(VerificationError):
                project_version(source, lambda: "1.7.2\n")


if __name__ == "__main__":
    unittest.main()
