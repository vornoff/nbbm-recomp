# Builds the launcher and its packages. See README.md.
#   make deps       download and build the third-party parts into build/deps (run by the other targets)
#   make launcher   the launcher in build/launcher/
#   make appimage   the portable AppImage
#   make windows    the portable Windows package (cross build with MinGW-w64)
TABLE ?= build/deps/irem_cpu.cpp
.DEFAULT_GOAL := launcher

# FM sound: ymfm (https://github.com/aaronsgiles/ymfm, fetched by make deps); without it PCM effects only.
YMFM ?= build/deps/ymfm/src
ifneq ($(wildcard $(YMFM)/ymfm_opm.cpp),)
FM_OBJS = build/fm.o build/opm.o
FM_HEADERS = $(addprefix $(YMFM)/,ymfm.h ymfm_fm.h ymfm_opm.h ymfm_fm.ipp)

build/opm.o: $(YMFM)/ymfm_opm.cpp $(FM_HEADERS)
	@mkdir -p $(@D)
	$(CXX) -O2 -std=c++17 -ffile-prefix-map=$(CURDIR)=. -c $< -o $@
endif

# Launcher with menus and shader presets (frontend/). Its third-party parts (Dear ImGui, miniz, librashader,
# Press Start 2P, the bundled slang presets) are downloaded and built into build/deps by tools/fetch_deps.sh
# (make deps); DEPS points elsewhere if they are already there.
# The game itself is not linked in: the launcher translates and compiles it on the first start
# (frontend/gamelib.h), with the translator of this source tree.
DEPS ?= build/deps
VERSION := $(shell head -n1 VERSION)
LAUNCHER_DIR = build/launcher
LAUNCHER_OBJ = build/launcher-obj
IMGUI = $(DEPS)/imgui
MINIZ = $(DEPS)/miniz
SDL_CFLAGS = $(shell sdl2-config --cflags)
SDL_LIBS = $(shell sdl2-config --libs)
LAUNCHER_CXXFLAGS = -O2 -std=c++17 -Wall -DMINIZ_NO_ZLIB_COMPATIBLE_NAMES -DNBBM_VERSION='"$(VERSION)"' \
	$(if $(FM_OBJS),-DNBBM_WITH_FM) -Ifrontend -I$(IMGUI) -I$(IMGUI)/backends -I$(MINIZ) \
	-I$(DEPS)/librashader -I$(GEKKO)/include -I$(JUICE)/include $(SDL_CFLAGS)
LAUNCHER_SRC = frontend/launcher.cpp frontend/neoui.cpp frontend/settings.cpp frontend/romset.cpp \
	frontend/fullscreen.cpp frontend/gamelib.cpp frontend/savestate.cpp
IMGUI_SRC = imgui.cpp imgui_draw.cpp imgui_tables.cpp imgui_widgets.cpp imgui_impl_sdl2.cpp imgui_impl_opengl3.cpp
# online play: GekkoNet's GekkoLib (rollback) and libjuice (ICE), both static
GEKKO = $(DEPS)/gekkonet
JUICE = $(DEPS)/libjuice
GEKKO_SRC = backend event game_session gekkonet input log net player replay replay_session spectator_session \
	storage stress_session sync
JUICE_SRC = addr agent base64 conn conn_mux conn_poll conn_thread const_time crc32 hash hmac ice juice log random \
	server stun tcp timestamp turn udp
NET_OBJS = $(LAUNCHER_OBJ)/netplay.o $(patsubst %,$(LAUNCHER_OBJ)/gekko/%.o,$(GEKKO_SRC)) \
	$(patsubst %,$(LAUNCHER_OBJ)/juice/%.o,$(JUICE_SRC))
LAUNCHER_OBJS = $(patsubst frontend/%.cpp,$(LAUNCHER_OBJ)/%.o,$(LAUNCHER_SRC)) \
	$(patsubst %.cpp,$(LAUNCHER_OBJ)/imgui/%.o,$(IMGUI_SRC)) $(LAUNCHER_OBJ)/miniz.o $(LAUNCHER_OBJ)/platform.o $(NET_OBJS)

$(LAUNCHER_OBJ)/netplay.o: frontend/netplay.c frontend/netplay.h VERSION | $(GEKKO)/include/gekkonet.h
	@mkdir -p $(@D)
	$(CC) -O2 -Wall -DNBBM_VERSION='"$(VERSION)"' -DGEKKONET_STATIC -DJUICE_STATIC -I$(GEKKO)/include -I$(JUICE)/include \
		$(SDL_CFLAGS) -c $< -o $@

$(LAUNCHER_OBJ)/gekko/%.o: $(GEKKO)/src/%.cpp
	@mkdir -p $(@D)
	$(CXX) -O2 -std=gnu++20 -w -DGEKKONET_STATIC -DGEKKONET_NO_ASIO -I$(GEKKO)/include -I$(GEKKO)/include/private \
		-I$(GEKKO)/thirdparty -ffile-prefix-map=$(CURDIR)=. -c $< -o $@

$(LAUNCHER_OBJ)/juice/%.o: $(JUICE)/src/%.c
	@mkdir -p $(@D)
	$(CC) -O2 -w -DJUICE_STATIC -DNO_SERVER -DUSE_NETTLE=0 -DRELEASE=1 -I$(JUICE)/include -I$(JUICE)/include/juice \
		-ffile-prefix-map=$(CURDIR)=. -c $< -o $@

$(GEKKO)/src/%.cpp:
	tools/fetch_deps.sh
$(JUICE)/src/%.c:
	tools/fetch_deps.sh
$(GEKKO)/include/gekkonet.h:
	tools/fetch_deps.sh

.PHONY: deps
deps $(IMGUI)/imgui.h $(MINIZ)/miniz.c $(DEPS)/librashader/librashader.h:
	tools/fetch_deps.sh

$(LAUNCHER_OBJ)/platform.o: frontend/platform.c frontend/platform.h
	@mkdir -p $(@D)
	$(CC) -O2 -Wall -c $< -o $@

$(LAUNCHER_OBJ)/%.o: frontend/%.cpp $(wildcard frontend/*.h) VERSION | $(IMGUI)/imgui.h $(MINIZ)/miniz.c $(DEPS)/librashader/librashader.h $(GEKKO)/include/gekkonet.h
	@mkdir -p $(@D)
	$(CXX) $(LAUNCHER_CXXFLAGS) -c $< -o $@

$(LAUNCHER_OBJ)/imgui/%.o: $(IMGUI)/%.cpp
	@mkdir -p $(@D)
	$(CXX) $(LAUNCHER_CXXFLAGS) -c $< -o $@

$(LAUNCHER_OBJ)/imgui/%.o: $(IMGUI)/backends/%.cpp
	@mkdir -p $(@D)
	$(CXX) $(LAUNCHER_CXXFLAGS) -c $< -o $@

$(LAUNCHER_OBJ)/miniz.o: $(MINIZ)/miniz.c
	@mkdir -p $(@D)
	$(CC) -O2 -DMINIZ_NO_ZLIB_COMPATIBLE_NAMES -I$(MINIZ) -c $< -o $@

# The FM synthesis (YMFM) lives in the launcher and is exported (-rdynamic) to the game library;
# frontend/fm_state.cpp compiles fm.cpp with save and restore for save states.
LAUNCHER_FM = $(if $(FM_OBJS),$(LAUNCHER_OBJ)/fm_state.o build/opm.o)
$(LAUNCHER_OBJ)/fm_state.o: frontend/fm_state.cpp frontend/fm_state.h fm.cpp $(FM_HEADERS)
	@mkdir -p $(@D)
	$(CXX) -O2 -std=c++17 -ffile-prefix-map=$(CURDIR)=. -I"$(YMFM)" -c $< -o $@

$(LAUNCHER_DIR)/nbbm-launcher: $(LAUNCHER_OBJS) $(LAUNCHER_FM)
	@mkdir -p $(@D)
	$(CXX) -rdynamic $^ $(SDL_LIBS) -lGL -ldl -lpthread -Wl,-rpath,'$$ORIGIN/../lib' -o $@

# The program with its font, the bundled shader presets and librashader.
.PHONY: launcher
launcher: $(LAUNCHER_DIR)/nbbm-launcher
	@mkdir -p $(LAUNCHER_DIR)/fonts
	cp -u $(DEPS)/fonts/PressStart2P-Regular.ttf $(LAUNCHER_DIR)/fonts/
	test -e $(LAUNCHER_DIR)/shaders || cp -R $(DEPS)/shaders $(LAUNCHER_DIR)/shaders
	cp -u $(DEPS)/librashader/librashader.so $(LAUNCHER_DIR)/

# Portable AppImage (tools/build_appimage.sh).
.PHONY: appimage
appimage:
	tools/build_appimage.sh

# Portable Windows package (zip) with Python, Capstone and TinyCC, cross-built with MinGW (tools/build_windows.sh).
.PHONY: windows
windows:
	YMFM="$(YMFM)" tools/build_windows.sh
