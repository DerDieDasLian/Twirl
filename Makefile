.DEFAULT_GOAL = build/twirl
PKGS = libpipewire-0.3 gio-2.0 wayland-client cairo xcursor
CFLAGS ?= -O2 -g -Wall -ffast-math
CFLAGS += -DVERSION=\"$(shell cat VERSION)\" -Ibuild $(shell pkg-config --cflags $(PKGS))
LDLIBS = $(shell pkg-config --libs $(PKGS)) -lm
WP = $(shell pkg-config --variable=pkgdatadir wayland-protocols)
XMLS = protocol/wlr-layer-shell-unstable-v1.xml $(WP)/stable/xdg-shell/xdg-shell.xml $(WP)/unstable/xdg-output/xdg-output-unstable-v1.xml

build/model.o: model.c model.h third_party/cgltf.h third_party/stb_image.h
	mkdir -p build
	$(CC) $(CFLAGS) -fno-finite-math-only -c -o $@ model.c

build/twirl: main.c VERSION model.h build/model.o $(XMLS)
	mkdir -p build
	for x in $(XMLS); do n=$$(basename $$x .xml); \
	  wayland-scanner client-header $$x build/$$n.h && wayland-scanner private-code $$x build/$$n.c || exit 1; done
	$(CC) $(CFLAGS) -o $@ main.c build/*.c build/model.o $(LDLIBS)
clean:
	rm -rf build
.PHONY: clean
