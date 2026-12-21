# Thin convenience wrapper around CMake + Ninja + CTest (CMakeLists.txt & CMakePresets.json).
# Direct usage also works identically:
#   cmake --preset native && cmake --build --preset native
#   ctest --preset native -j$(nproc)

.PHONY: all fastc prof-dump style-check fc-gates fc-release fc-update-server build-tests \
        check test test-all test-platforms ctest lint repetition gate \
        test-ui test-widgets test-sw-render test-scratch test-treemap test-decisions \
        test-render test-prof test-recovery test-project test-plugins test-modules \
        test-musicplayer test-updater \
        export export-win wasm run-demo run-tetris run-musicplayer clean

APP                 ?= demo
APP_VERSION         ?=
UPDATE_URL          ?=
UPDATE_FALLBACK_URL ?=
UPDATE_TOKEN        ?=
UPDATE_PUBKEY       ?=
EXPORT_MEDIA        ?= OFF
EXPORT_UPDATER      ?= OFF

NATIVE_PRESET := $(if $(shell command -v clang 2>/dev/null),native,native-cc)
NATIVE_DIR    := build/native
WIN64_DIR     := build/win64
WASM_DIR      := build/wasm32

EXPORT_CMAKE_ARGS := \
	-DFASTC_APP_VERSION='$(APP_VERSION)' \
	-DFASTC_UPDATE_URL='$(UPDATE_URL)' \
	-DFASTC_UPDATE_FALLBACK_URL='$(UPDATE_FALLBACK_URL)' \
	-DFASTC_UPDATE_TOKEN='$(UPDATE_TOKEN)' \
	-DFASTC_UPDATE_PUBKEY='$(UPDATE_PUBKEY)' \
	-DFASTC_EXPORT_MEDIA=$(EXPORT_MEDIA) \
	-DFASTC_EXPORT_UPDATER=$(EXPORT_UPDATER)

$(NATIVE_DIR)/build.ninja: CMakeLists.txt CMakePresets.json
	cmake --preset $(NATIVE_PRESET)

all: $(NATIVE_DIR)/build.ninja
	cmake --build $(NATIVE_DIR) --target fastc prof_dump fc_release fc_update_server

fastc: $(NATIVE_DIR)/build.ninja
	cmake --build $(NATIVE_DIR) --target fastc

prof-dump: $(NATIVE_DIR)/build.ninja
	cmake --build $(NATIVE_DIR) --target prof_dump

style-check: $(NATIVE_DIR)/build.ninja
	cmake --build $(NATIVE_DIR) --target style_check

fc-gates: $(NATIVE_DIR)/build.ninja
	cmake --build $(NATIVE_DIR) --target fc_gates


fc-release: $(NATIVE_DIR)/build.ninja
	cmake --build $(NATIVE_DIR) --target fc_release

fc-update-server: $(NATIVE_DIR)/build.ninja
	cmake --build $(NATIVE_DIR) --target fc_update_server

build-tests: $(NATIVE_DIR)/build.ninja
	cmake --build $(NATIVE_DIR) --target build_tests

# Standalone exports (read services/targets/version from apps/$(APP)/app.conf)
export:
	@cmake --preset $(NATIVE_PRESET) $(EXPORT_CMAKE_ARGS) >/dev/null
	@cmake --build $(NATIVE_DIR) --target app_$(APP)

export-win:
	@cmake --preset win64 $(EXPORT_CMAKE_ARGS) >/dev/null
	@cmake --build $(WIN64_DIR) --target app_$(APP)

.PHONY: install-local smoke-win
install-local: export
	@scripts/install_local.sh '$(APP)'

smoke-win: export-win
	@scripts/smoke_win.sh '$(APP)'

wasm:
	cmake --preset wasm32
	cmake --build $(WASM_DIR) --target app_$(APP)

# Testing & verification
test-all: $(NATIVE_DIR)/build.ninja
	@scripts/run_tests.sh

check: $(NATIVE_DIR)/build.ninja
	@scripts/check.sh $(NATIVE_DIR)

test: $(NATIVE_DIR)/build.ninja
	@echo 'Development: units and native scenarios only; use make test-all for integration and gates.'
	cmake --build $(NATIVE_DIR) --target check_dev
	ctest --preset native --no-tests=error -j$$(nproc) -L '^(unit|scenarios)$$'

test-platforms: APP = musicplayer
test-platforms: export export-win
	@scripts/portability_check.sh --elf bin/$(APP) --pe bin/$(APP).exe

ctest: build-tests
	ctest --preset native -j$$(nproc)

lint: style-check
	./bin/style_check

# Advisory only; include staged, unstaged and new C sources.
repetition: $(NATIVE_DIR)/build.ninja
	@cmake --build $(NATIVE_DIR) --target repetition >/dev/null
	./bin/repetition check . --base "$${BASE:-HEAD}"

gate: fastc prof-dump style-check fc-gates
	ctest --preset native --no-tests=error --output-on-failure -j$(shell nproc 2>/dev/null || echo 4) -L '^gate$$'

test-ui: build-tests
	ctest --preset native -R '^test-ui$$'
test-widgets: build-tests
	ctest --preset native -R '^test-widgets$$'
test-sw-render: build-tests
	ctest --preset native -R '^test-sw-render$$'
test-scratch: build-tests
	ctest --preset native -R '^test-scratch$$'
test-treemap: build-tests
	ctest --preset native -R '^test-treemap$$'
test-decisions: build-tests
	ctest --preset native -R '^test-decisions$$'
test-render: build-tests
	ctest --preset native -R '^test-render$$'
test-prof: build-tests
	ctest --preset native -R '^test-prof$$'
test-modules: build-tests
	ctest --preset native -R '^test-modules$$'
test-recovery: build-tests
	ctest --preset native -R '^test-recovery(-c)?$$'
test-project: fastc
	ctest --preset native -R '^test-project$$'
test-plugins: fastc
	ctest --preset native -R '^test-plugins$$'
.PHONY: check-library
check-library: $(NATIVE_DIR)/build.ninja
	cmake --build $(NATIVE_DIR) --target library-test
	./$(NATIVE_DIR)/tests/library-test

test-musicplayer: fastc
	cmake --build $(NATIVE_DIR) --target check_player_inputs
	ctest --preset native --no-tests=error -j$$(nproc) -R '^test-musicplayer(-|$$)'
test-updater: build-tests
	ctest --preset native -R '^test-updater$$'

run-demo: fastc
	./bin/fastc --app apps/demo

run-tetris: fastc
	./bin/fastc --app apps/tetris

run-musicplayer: fastc
	./bin/fastc --app apps/musicplayer

clean:
	rm -rf build bin
