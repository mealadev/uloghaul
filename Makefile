PROJECT_NAME := uloghaul

all:
	@cmake -B build -S . -DCMAKE_BUILD_TYPE=Release
	@cmake --build build -j$$(nproc)
	@size build/$(PROJECT_NAME)

debug:
	@cmake -B build -S . -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
	@cmake --build build -j$$(nproc)
	@size build/$(PROJECT_NAME)

test:
	@cmake -B build -S . -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
	@cmake --build build -j$$(nproc)
	@ctest --test-dir build --output-on-failure

format:
	@astyle --quiet --options=astylerc "src/*.cpp,*.hpp"
	@astyle --quiet --options=astylerc "tests/*.cpp,*.hpp"

check-format:
	@{ astyle --dry-run --formatted --options=astylerc "src/*.cpp,*.hpp"; astyle --dry-run --formatted --options=astylerc "tests/*.cpp,*.hpp"; } | grep Formatted \
		&& { echo "run 'make format'"; exit 1; } || echo "formatting OK"

install:
	@bash install.sh

clean:
	@rm -rf build
	@echo "All build artifacts removed"

.PHONY: all debug test format check-format install clean
