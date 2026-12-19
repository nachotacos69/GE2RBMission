.DEFAULT_GOAL := all
OUTPUT_DIR ?= /storage/emulated/0/GEB_TOOLS/GE2RBMission
VITA_BUILD = build/vita
VITASDK ?= $(HOME)/vitasdk
INPUT_ROOT ?= /storage/emulated/0/Vita3K/ux0/app/PCSE00789

all: vita

.PHONY: data vita vite-clean clean
data:
	python3 -B tools/build_ge2rb_vita_data.py --input-root "$(INPUT_ROOT)" --output build/data

vita:
	cmake -S src/PSVITA -B $(VITA_BUILD) \
	  -DCMAKE_TOOLCHAIN_FILE="$(VITASDK)/share/vita.toolchain.cmake" \
	  -DCMAKE_CXX_COMPILER="$(VITASDK)/bin/arm-vita-eabi-c++" \
	  -DCMAKE_BUILD_TYPE=Release \
	  -DGE2RB_VITA_PACKAGE_DIR="$(OUTPUT_DIR)" \
	  -DGE2RB_INPUT_ROOT="$(INPUT_ROOT)"
	cmake --build $(VITA_BUILD) --parallel 2

clean:
	cmake -E rm -rf $(VITA_BUILD)
