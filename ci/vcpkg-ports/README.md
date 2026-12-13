Ports here override the ones at vcpkg.json's builtin-baseline.

- libgme: vcpkg master's port (microsoft/vcpkg 17d16f55, #55637). The baseline's port downloads from Bitbucket, which removed the repository (HTTP 410). Delete this overlay once the baseline is at or past that commit.
