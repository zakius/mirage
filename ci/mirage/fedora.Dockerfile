# Build image for the Fedora packages (ci/mirage/build.sh): the base release with
# ci/fedora-depends.sh already run, so a build starts without installing anything.
ARG BASE
FROM ${BASE}
WORKDIR /deps
COPY fedora-depends.sh ci/
RUN sh -eux ci/fedora-depends.sh && dnf clean all
