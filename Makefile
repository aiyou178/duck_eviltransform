.DEFAULT_GOAL := all
# extension-ci-tools passes this unquoted to CMake. Keep paths with spaces intact.
PROJ_DIR := .

EXTENSION_NAME := eviltransform
USE_UNSTABLE_C_API := 0
TARGET_DUCKDB_VERSION := v1.2.0
EXTENSION_VERSION := 0.2.0

BUILD_DIR ?= build/release
DUCKDB ?= duckdb
PYTHON ?= python3
PYTHON_BIN ?= $(PYTHON)

# Use the platform selected by extension-ci-tools for both metadata writers.
EFFECTIVE_PLATFORM = $(if $(DUCKDB_PLATFORM),$(DUCKDB_PLATFORM),$(strip $(shell $(PYTHON_BIN) -c "from pathlib import Path;print(Path('configure/platform.txt').read_text().strip())")))
CMAKE_EXTRA_BUILD_FLAGS += -DDUCKDB_PLATFORM=$(EFFECTIVE_PLATFORM)

.PHONY: all configure configure_ci release debug test test_release test_debug test_integration clean wasm_eh wasm_threads set_duckdb_tag set_duckdb_version output_distribution_matrix

all: release

ifneq ($(filter wasm_eh wasm_threads,$(DUCKDB_PLATFORM) $(MAKECMDGOALS)),)

configure configure_ci:
	$(PYTHON_BIN) scripts/build_wasm.py configure --platform $(or $(DUCKDB_PLATFORM),wasm_eh) --version $(EXTENSION_VERSION)

release:
	$(PYTHON_BIN) scripts/build_wasm.py build --platform $(or $(DUCKDB_PLATFORM),wasm_eh) --version $(EXTENSION_VERSION)

wasm_eh wasm_threads:
	$(PYTHON_BIN) scripts/build_wasm.py build --platform $@ --version $(EXTENSION_VERSION)

set_duckdb_tag set_duckdb_version:
	@echo "NOP"

output_distribution_matrix:
	cat extension-ci-tools/config/distribution_matrix.json

clean:
	$(PYTHON_BIN) -c "import shutil; from pathlib import Path; [shutil.rmtree(p, ignore_errors=True) for p in (Path('build'), Path('cmake_build'), Path('configure'))]"

else

include extension-ci-tools/makefiles/c_api_extensions/base.Makefile
include extension-ci-tools/makefiles/c_api_extensions/c_cpp.Makefile

configure: venv platform extension_version

platform configure/extension_version.txt: venv

release: build_extension_library_release build_extension_with_metadata_release

debug: build_extension_library_debug build_extension_with_metadata_debug

test: test_release

test_release: test_extension_release

test_debug: test_extension_debug

test_integration:
	$(PYTHON) test/integration.py --duckdb $(DUCKDB) --extension $(BUILD_DIR)/eviltransform.duckdb_extension

clean: clean_build clean_cmake clean_configure

endif
