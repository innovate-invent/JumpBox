# Build and test JumpBox in containers.
PODMAN ?= podman
OUT ?= build/out
COSMOCC_VERSION = 4.0.2
COSMOCC_ZIP = cosmocc-$(COSMOCC_VERSION).zip
COSMOCC_URL ?= https://github.com/jart/cosmopolitan/releases/download/$(COSMOCC_VERSION)/$(COSMOCC_ZIP)
ZIG_VERSION = 0.17.1
ZIG_TAR = zig-x86_64-linux-$(ZIG_VERSION).tar.xz
ZIG_URL ?= https://ziglang.org/download/$(ZIG_VERSION)/$(ZIG_TAR)
RUN = $(PODMAN) run --rm --network=none -v $(CURDIR):/src:ro -v $(abspath $(OUT)):/out

.PHONY: all image test-image portable test suites test-aarch64
all: portable

downloads/$(COSMOCC_ZIP):
	mkdir -p downloads
	curl -fL -o $@.part $(COSMOCC_URL)
	mv $@.part $@

downloads/$(ZIG_TAR):
	mkdir -p downloads
	curl -fL -o $@.part $(ZIG_URL)
	mv $@.part $@

image: downloads/$(COSMOCC_ZIP) downloads/$(ZIG_TAR)
	cd downloads && sha256sum -c ../checksums/$(COSMOCC_ZIP).sha256 ../checksums/$(ZIG_TAR).sha256
	$(PODMAN) build -t localhost/jumpbox-build -f container/Containerfile downloads

test-image: image
	$(PODMAN) build -t localhost/jumpbox-test -f container/Containerfile.test container

portable: image
	mkdir -p $(OUT)
	$(RUN) localhost/jumpbox-build /src/scripts/build-portable.sh

test: test-image portable
	$(RUN) localhost/jumpbox-test bash /src/tests/smoke.sh

suites: test-image portable
	$(RUN) localhost/jumpbox-test bash /src/tests/suite.sh

test-aarch64: test-image portable
	$(RUN) localhost/jumpbox-test bash /src/tests/aarch64.sh
