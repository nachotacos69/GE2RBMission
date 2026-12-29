.DEFAULT_GOAL := all
OUTPUT_DIR ?= /storage/emulated/0/GEB_TOOLS/GE2RBMission
VITA_BUILD = build/vita
VITASDK ?= $(HOME)/vitasdk
INPUT_ROOT ?= /storage/emulated/0/Vita3K/ux0/app/PCSE00789
FAGDEC_ROOT ?= /storage/emulated/0/GE2RB/PCSE00789_FAGDEC

all: vita patches

.PHONY: data vita patches vite-clean clean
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

patches:
	VITASDK="$(VITASDK)" python3 -B tools/build_ge2rb_patches.py \
	  --input-root "$(FAGDEC_ROOT)" --output "$(OUTPUT_DIR)/patches/PCSE00789/01.01"
	mkdir -p "$(OUTPUT_DIR)/data"
	cp "$(OUTPUT_DIR)/patches/PCSE00789/01.01/fself/bin/missionorder.self" "$(OUTPUT_DIR)/data/missionorder.self"
	cp "$(OUTPUT_DIR)/patches/PCSE00789/01.01/fself/self_auth.bin" "$(OUTPUT_DIR)/data/self_auth.bin"

clean:
	cmake -E rm -rf $(VITA_BUILD)
