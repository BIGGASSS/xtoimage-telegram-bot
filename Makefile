BLOOD ?= blood
CFLAGS ?= -O3 -g
PKGS = pangocairo libpng libjpeg libwebpdemux libwebp libcurl
CPPFLAGS += $(shell pkg-config --cflags $(PKGS))
LDLIBS += $(shell pkg-config --libs $(PKGS)) -lgif -lm

.PHONY: all check test demo bench bench-video clean
all: build/libxto.a
	$(BLOOD) build -o build/xtoimage-bot

build/%.o: native/%.c
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=c11 -Wall -Wextra -c $< -o $@

build/libxto.a: build/draw.o build/picture.o build/http.o
	$(AR) rcs $@ $^

check: build/libxto.a
	$(BLOOD) check
	$(BLOOD) lint

test: build/libxto.a
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/picture.c build/picture.o $(LDLIBS) -o build/test-picture
	./build/test-picture
	$(BLOOD) test --release

demo bench: build/libxto.a
	$(BLOOD) build xto.examples.main -o build/showcase
	./build/showcase $@

bench-video: build/libxto.a
	$(BLOOD) build xto.bench_video.main -o build/bench-video
	./build/bench-video

clean:
	rm -rf build
