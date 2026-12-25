.PHONY: deps build gui test run run-gui apk usb install uninstall clean

IMGUI_DIR := gui/third_party/imgui
IMGUI_SRCS := \
	$(IMGUI_DIR)/imgui.cpp \
	$(IMGUI_DIR)/imgui_draw.cpp \
	$(IMGUI_DIR)/imgui_tables.cpp \
	$(IMGUI_DIR)/imgui_widgets.cpp \
	$(IMGUI_DIR)/backends/imgui_impl_sdl2.cpp \
	$(IMGUI_DIR)/backends/imgui_impl_opengl3.cpp

PW_CFLAGS := -I/usr/include/pipewire-0.3 -I/usr/include/spa-0.2 -D_REENTRANT
SDL_CFLAGS := $(shell pkg-config --cflags sdl2 gl)
SDL_LIBS := $(shell pkg-config --libs sdl2 gl)

deps:
	@if [ ! -d "$(IMGUI_DIR)" ]; then \
		git clone --depth 1 --branch v1.91.8 https://github.com/ocornut/imgui.git "$(IMGUI_DIR)"; \
	fi
	@if [ ! -x "gui/third_party/dectalk/dist/say" ]; then \
		if [ ! -d "gui/third_party/dectalk" ]; then \
			git clone --depth 1 https://github.com/dectalk/dectalk.git gui/third_party/dectalk; \
		fi; \
		cd gui/third_party/dectalk/src && ./autogen.sh && ./configure && make -j$$(nproc); \
	fi
	@if [ ! -x "bin/yt-dlp" ]; then \
		mkdir -p bin && curl -fL https://github.com/yt-dlp/yt-dlp/releases/latest/download/yt-dlp -o bin/yt-dlp && chmod +x bin/yt-dlp; \
	fi
	@if [ ! -x "bin/deno" ]; then \
		mkdir -p bin && curl -fL https://github.com/denoland/deno/releases/latest/download/deno-x86_64-unknown-linux-gnu.zip -o /tmp/deno.zip \
		&& python3 -m zipfile -e /tmp/deno.zip bin && chmod +x bin/deno && rm -f /tmp/deno.zip; \
	fi

build:
	go build -o lowmic ./cmd/lowmic

gui: lowmic-gui

lowmic-gui: gui/main.cpp gui/tts.cpp gui/tts.h gui/mpv_player.cpp gui/mpv_player.h gui/net_receiver.cpp gui/net_receiver.h internal/audio/ringbuf.c internal/audio/pipewire.c
	gcc -O2 -std=gnu11 $(PW_CFLAGS) -c internal/audio/ringbuf.c -o gui/ringbuf.o
	gcc -O2 -std=gnu11 $(PW_CFLAGS) -c internal/audio/pipewire.c -o gui/pipewire.o
	g++ -O2 -std=c++17 -I$(IMGUI_DIR) -I$(IMGUI_DIR)/backends $(PW_CFLAGS) $(SDL_CFLAGS) \
		gui/main.cpp gui/tts.cpp gui/mpv_player.cpp gui/net_receiver.cpp $(IMGUI_SRCS) gui/ringbuf.o gui/pipewire.o \
		-lpipewire-0.3 $(SDL_LIBS) -lpthread -lm -ldl -o lowmic-gui

test:
	go test -v ./...

run: build
	./lowmic

run-gui: lowmic-gui
	./lowmic-gui

apk:
	./scripts/build-apk.sh

usb:
	./scripts/usb-connect.sh

install: build lowmic-gui
	./scripts/install.sh

uninstall:
	./scripts/uninstall.sh

clean:
	rm -f lowmic lowmic-gui gui/*.o
	rm -rf dist android/build android/build-cli android/app/build
