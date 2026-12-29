CC = clang
MIN = -mmacosx-version-min=14.0
CFLAGS = -Ibuild -std=c11 -O2 -g -Wall -Wextra -Wshadow $(MIN)
OBJCFLAGS = -fobjc-arc -O2 -g -Wall -Wextra $(MIN)
CORELIBS = -framework CoreFoundation -framework CoreGraphics -framework ImageIO -framework IOKit
CORE = $(patsubst core/%.c,build/%.o,$(wildcard core/*.c))
HEAD = $(wildcard core/*.h) build/blender.inc
APP = ds4-gui.app
DS4 = ../ds4

all: $(APP)

build/%.o: core/%.c $(HEAD) | build
	$(CC) $(CFLAGS) -c $< -o $@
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

# ds4-server with the "inject" field and /v1/status, built from a copy: $(DS4) is never written.
build/ds4-server: $(wildcard patch/*.patch) $(wildcard $(DS4)/*.c $(DS4)/*.h $(DS4)/*.m $(DS4)/*.inc $(DS4)/Makefile) | build
	rm -rf build/ds4
	rsync -a --exclude=/gguf --exclude='*.gguf' --exclude=/.git $(DS4)/ build/ds4/
	cat patch/inject.patch patch/status.patch patch/toolerror.patch | patch -d build/ds4 -p1
	$(MAKE) -C build/ds4 ds4-server
	cp build/ds4/ds4-server $@
build:
	mkdir -p build
build/blender.inc: core/blender.py | build
	(echo "static const"; xxd -i -n blender_py $<) > $@

# Memory errors and data races need separate builds; make -j runs them together.
test: test-asan test-tsan test-ui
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

clean:
	rm -rf build $(APP)
.PHONY: all test test-asan test-tsan test-ui clean
