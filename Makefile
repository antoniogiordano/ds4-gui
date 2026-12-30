CC = clang
CFLAGS = -std=c11 -O2 -g -Wall -Wextra -Wshadow $(MIN)
ifeq ($(shell uname -s),Darwin)
MIN = -mmacosx-version-min=14.0
OBJCFLAGS = -fobjc-arc -O2 -g -Wall -Wextra $(MIN)
CORELIBS = -framework CoreFoundation -framework CoreGraphics -framework ImageIO -framework IOKit
else
MIN = -D_GNU_SOURCE $(shell pkg-config --cflags gdk-pixbuf-2.0)
CORELIBS = $(shell pkg-config --libs gdk-pixbuf-2.0) -ldl -lm -pthread
UI = $(wildcard ui/linux/*.c)
UIFLAGS = $(shell pkg-config --cflags gtk4) -Wno-unused-parameter
UILIBS = $(shell pkg-config --libs gtk4)
# How ds4 is built for the graphics card: cuda-generic, cuda-spark or strix-halo (see its Makefile).
GPU = cuda-generic
endif
CORE = $(patsubst core/%.c,build/%.o,$(wildcard core/*.c))
HEAD = $(wildcard core/*.h)
ifeq ($(shell uname -s),Darwin)
APP = ds4-gui.app
else
APP = ds4-gui-linux
endif
DS4 = ../ds4

all: $(APP)

build/%.o: core/%.c $(HEAD) | build
	$(CC) $(CFLAGS) -c $< -o $@
ifeq ($(shell uname -s),Darwin)
build/main.o: ui/main.m ui/harnesses.m $(HEAD) | build
	$(CC) $(OBJCFLAGS) -c $< -o $@
# Assembled aside and swapped in, so an open copy of the app keeps running.
$(APP): $(CORE) build/main.o ui/Info.plist build/ds4-server $(wildcard harnesses/*/*)
	rm -rf build/$(APP)
	mkdir -p build/$(APP)/Contents/MacOS
	cp ui/Info.plist build/$(APP)/Contents/Info.plist
	mkdir -p build/$(APP)/Contents/Resources
	cp -R harnesses build/$(APP)/Contents/Resources/
	cp build/ds4-server build/$(APP)/Contents/MacOS/ds4-server
	$(CC) $(MIN) $(CORE) build/main.o -framework Cocoa -framework QuartzCore $(CORELIBS) -o build/$(APP)/Contents/MacOS/ds4-gui
	codesign --force --sign - build/$(APP)/Contents/MacOS/ds4-server
	codesign --force --sign - build/$(APP)
	rm -rf $(APP)
	mv build/$(APP) $(APP)
else
build/ds4-gui: $(UI) ui/linux/ui.h $(CORE)
	$(CC) $(CFLAGS) $(UIFLAGS) $(UI) $(CORE) $(UILIBS) $(CORELIBS) -o $@
# Assembled aside and swapped in, so an open copy of the app keeps running.
$(APP): build/ds4-gui build/ds4-server $(wildcard harnesses/*/*)
	rm -rf build/$(APP)
	mkdir -p build/$(APP)
	cp -R harnesses build/ds4-gui build/ds4-server build/$(APP)/
	rm -rf $(APP)
	mv build/$(APP) $(APP)
# In the menu of the desktop, for this user. The app stays in this folder.
install: $(APP)
	mkdir -p $(HOME)/.local/share/applications
	sed 's|@APP@|$(CURDIR)/$(APP)/ds4-gui|' ui/linux/ds4-gui.desktop > $(HOME)/.local/share/applications/io.github.antoniogiordano.ds4gui.desktop
endif

# ds4-server with the "inject" field and /v1/status, built from a copy: $(DS4) is never written.
build/ds4-server: $(wildcard patch/*.patch) $(wildcard $(DS4)/*.c $(DS4)/*.h $(DS4)/*.m $(DS4)/*.inc $(DS4)/Makefile) | build
	rm -rf build/ds4
	rsync -a --exclude=/gguf --exclude='*.gguf' --exclude=/.git $(DS4)/ build/ds4/
	cat patch/inject.patch patch/status.patch patch/toolerror.patch | patch -d build/ds4 -p1
	$(MAKE) -C build/ds4 $(if $(GPU),$(GPU),ds4-server)
	cp build/ds4/ds4-server $@
build:
	mkdir -p build

# Memory errors and data races need separate builds; make -j runs them together.
ifeq ($(shell uname -s),Darwin)
test: test-asan test-tsan test-ui
else
test: test-asan test-tsan test-gtk
endif
test-asan test-tsan: test-%: build/test-%
	DS4_BLENDER_HIDDEN=1 ./build/test-$*
build/test-asan: SAN = -fsanitize=address,undefined -fno-sanitize-recover=undefined
build/test-tsan: SAN = -fsanitize=thread
build/test-asan build/test-tsan: test/test.c $(wildcard core/*.c) $(HEAD) | build
	$(CC) $(CFLAGS) -O1 $(SAN) test/test.c $(wildcard core/*.c) $(CORELIBS) -o $@

# The real window with drops and pastes from private pasteboards.
test-ui: build/test-ui
	./build/test-ui build
build/test-ui: test/ui_test.m ui/main.m ui/harnesses.m $(CORE) | build
	$(CC) $(OBJCFLAGS) test/ui_test.m $(CORE) -framework Cocoa -framework QuartzCore $(CORELIBS) -o $@

# The same for Linux; without a screen: xvfb-run -a make test-gtk. The system keeps its fonts in memory: not a leak.
test-gtk: build/test-gtk
	ASAN_OPTIONS=detect_leaks=0 GTK_A11Y=none ./build/test-gtk
build/test-gtk: test/gtk_test.c $(UI) ui/linux/ui.h $(wildcard core/*.c) $(HEAD) | build
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined $(UIFLAGS) test/gtk_test.c ui/linux/rows.c ui/linux/harnesses.c $(wildcard core/*.c) $(UILIBS) $(CORELIBS) -o $@

# Runs one task without a window, for bench/ (see bench/README.md).
build/bench-run: bench/run.c $(CORE)
	$(CC) $(CFLAGS) $^ $(CORELIBS) -o $@

clean:
	rm -rf build $(APP)
.PHONY: all install test test-asan test-tsan test-ui test-gtk clean
