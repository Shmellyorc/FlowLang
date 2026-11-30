"""Install the official Qt SDK, including the split Windows x64 repository."""
import sys

from aqt import main
from aqt.metadata import QtRepoProperty

if __name__ == "__main__":
    if sys.argv[1:5] == ["install-qt", "windows", "desktop", "6.12.1"]:
        upstream_extension = QtRepoProperty.extension_for_arch

        def extension_for_arch(architecture, version_at_least_six):
            if architecture == "win64_msvc2022_64":
                return "msvc2022_64"
            return upstream_extension(architecture, version_at_least_six)

        QtRepoProperty.extension_for_arch = staticmethod(extension_for_arch)
    sys.exit(main())
