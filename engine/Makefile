CXX ?= g++
CC ?= gcc
CXXFLAGS = -std=c++17 -O2 -Wall -pthread -Iinclude -Ithird_party/kissfft
CFLAGS = -O2 -Iinclude -Ithird_party/kissfft
RT_CFLAGS = -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Ic/include
BUILD = build

# On Windows (MinGW), static-link the C++ runtime so the exe doesn't depend
# on finding a matching libstdc++/libgcc DLL on PATH at runtime. On Linux
# (e.g. the Docker deploy image) dynamic linking against the image's own
# libstdc++ is normal and simpler, so STATIC defaults to empty there.
ifeq ($(OS),Windows_NT)
    EXE_EXT = .exe
    STATIC ?= -static
else
    EXE_EXT =
    STATIC ?=
endif

BIN = $(BUILD)/swara_engine$(EXE_EXT)

CPP_SRCS = src/main.cpp src/wav_io.cpp src/biquad.cpp src/delay_line.cpp src/spectral_gate.cpp src/limiter.cpp
C_SRCS = third_party/kissfft/kiss_fft.c third_party/kissfft/kiss_fftr.c

CPP_OBJS = $(patsubst src/%.cpp,$(BUILD)/%.o,$(CPP_SRCS))
C_OBJS = $(patsubst third_party/kissfft/%.c,$(BUILD)/kissfft_%.o,$(C_SRCS))
RT_SRCS = c/src/swara_ring.c c/src/swara_limiter.c
RT_OBJS = $(patsubst c/src/%.c,$(BUILD)/rt_%.o,$(RT_SRCS))

.PHONY: all clean test test-asan test-tsan engine-tsan coverage fuzz fuzz-libfuzzer objc-test

all: $(BIN)

$(BIN): $(CPP_OBJS) $(C_OBJS) $(RT_OBJS) | $(BUILD)
	$(CXX) $(CPP_OBJS) $(C_OBJS) $(RT_OBJS) $(STATIC) -pthread -lm -o $@

$(BUILD)/%.o: src/%.cpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -Ic/include -c $< -o $@

$(BUILD)/rt_%.o: c/src/%.c | $(BUILD)
	$(CC) $(RT_CFLAGS) -c $< -o $@

$(BUILD)/kissfft_%.o: third_party/kissfft/%.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD):
	mkdir -p $(BUILD)

clean:
	rm -rf $(BUILD)

# ---- C11 module tests -------------------------------------------------
# make test          plain build + tests
# make test-asan     AddressSanitizer + UndefinedBehaviorSanitizer
# make test-tsan     ThreadSanitizer (ring buffer producer/consumer stress)
TEST_SRC = c/tests/test_main.c c/src/swara_ring.c c/src/swara_limiter.c
TEST_FLAGS = -std=c11 -g -Wall -Wextra -Wpedantic -Werror -Ic/include -pthread
TEST_BIN = $(BUILD)/c_tests

test: | $(BUILD)
	$(CC) $(TEST_FLAGS) -O2 $(TEST_SRC) -lm -o $(TEST_BIN)
	./$(TEST_BIN)

test-asan: | $(BUILD)
	$(CC) $(TEST_FLAGS) -O1 -fsanitize=address,undefined -fno-sanitize-recover=all $(TEST_SRC) -lm -o $(TEST_BIN)_asan
	./$(TEST_BIN)_asan

test-tsan: | $(BUILD)
	$(CC) $(TEST_FLAGS) -O1 -fsanitize=thread $(TEST_SRC) -lm -o $(TEST_BIN)_tsan
	./$(TEST_BIN)_tsan

# Whole engine under ThreadSanitizer (exercises the threaded pipeline). Output: build_tsan/swara_engine
engine-tsan:
	mkdir -p build_tsan
	$(CC) -std=c11 -O1 -g -fsanitize=thread -Ic/include -c c/src/swara_ring.c -o build_tsan/rt_ring.o
	$(CC) -std=c11 -O1 -g -fsanitize=thread -Ic/include -c c/src/swara_limiter.c -o build_tsan/rt_lim.o
	$(CC) -O1 -g -fsanitize=thread -Iinclude -Ithird_party/kissfft -c third_party/kissfft/kiss_fft.c -o build_tsan/kf.o
	$(CC) -O1 -g -fsanitize=thread -Iinclude -Ithird_party/kissfft -c third_party/kissfft/kiss_fftr.c -o build_tsan/kfr.o
	$(CXX) -std=c++17 -O1 -g -fsanitize=thread -pthread -Iinclude -Ic/include -Ithird_party/kissfft src/main.cpp src/wav_io.cpp src/biquad.cpp src/delay_line.cpp src/spectral_gate.cpp src/limiter.cpp build_tsan/rt_ring.o build_tsan/rt_lim.o build_tsan/kf.o build_tsan/kfr.o -lm -o build_tsan/swara_engine

# Line coverage of the C module (gcov). Prints a per-file summary.
coverage: | $(BUILD)
	mkdir -p $(BUILD)/cov
	cd $(BUILD)/cov && $(CC) -std=c11 -O0 -g --coverage -I../../c/include -pthread ../../c/tests/test_main.c ../../c/src/swara_ring.c ../../c/src/swara_limiter.c -lm -o t && ./t && gcov -b -o . t-swara_ring.gcda t-swara_limiter.gcda | grep -A3 "File '../../c/src"

# Fuzzing: clang libFuzzer if available, otherwise the standalone random driver (gcc or clang).
FUZZ_SECS ?= 30
fuzz: | $(BUILD)
	$(CC) -std=c11 -g -O1 -DFUZZ_STANDALONE -fsanitize=address,undefined -fno-sanitize-recover=all -Ic/include c/tests/fuzz_rt.c c/src/swara_ring.c c/src/swara_limiter.c -lm -o $(BUILD)/fuzz_standalone
	./$(BUILD)/fuzz_standalone 1000000

fuzz-libfuzzer: | $(BUILD)
	clang -std=c11 -g -O1 -fsanitize=fuzzer,address,undefined -Ic/include c/tests/fuzz_rt.c c/src/swara_ring.c c/src/swara_limiter.c -lm -o $(BUILD)/fuzz_lf
	./$(BUILD)/fuzz_lf -max_total_time=$(FUZZ_SECS)

# ---- Objective-C wrappers (built with GNUstep on Linux; also valid on macOS/iOS toolchains) ----
# Needs: gobjc, libgnustep-base-dev, gnustep-make.   make objc-test
# The C11 files are compiled as C; only the .m files are compiled as Objective-C.
OBJC_FLAGS = -std=gnu11 -O1 -g -Wall -Wno-unused-parameter -Wno-expansion-to-defined `gnustep-config --objc-flags` -Ic/include -Iobjc/include
objc-test: | $(BUILD)
	$(CC) -std=c11 -O1 -g -Wall -Wextra -Wpedantic -Werror -Ic/include -c c/src/swara_ring.c -o $(BUILD)/objc_ring.o
	$(CC) -std=c11 -O1 -g -Wall -Wextra -Wpedantic -Werror -Ic/include -c c/src/swara_limiter.c -o $(BUILD)/objc_lim.o
	$(CC) $(OBJC_FLAGS) -c objc/src/SWRingBuffer.m -o $(BUILD)/SWRingBuffer.o
	$(CC) $(OBJC_FLAGS) -c objc/src/SWLimiter.m -o $(BUILD)/SWLimiter.o
	$(CC) $(OBJC_FLAGS) -c objc/tests/main.m -o $(BUILD)/objc_main.o
	$(CC) $(BUILD)/objc_ring.o $(BUILD)/objc_lim.o $(BUILD)/SWRingBuffer.o $(BUILD)/SWLimiter.o $(BUILD)/objc_main.o `gnustep-config --base-libs` -pthread -lm -o $(BUILD)/objc_tests
	./$(BUILD)/objc_tests

# ---- Networking module: RTP/UDP, G.711, Opus, jitter buffer (src/net/) ----
# Linux/POSIX only; needs libopus (apt install libopus-dev pkg-config).
#   make net                 tools in build/net/
#   make net-test            unit tests      make net-test-asan   same under ASan+UBSan
#   make net-fuzz            1,000,000 random RTP packets under ASan+UBSan (gcc or clang)
#   make net-fuzz-libfuzzer  clang libFuzzer on the depacketizer, FUZZ_SECS seconds
#   make net-bench           codec table + loss sweep on test_audio/ (run gen_test_signal.py first)
#   make net-loopback        real UDP/TCP loopback test (tools/net_loopback_test.py)
NET_DIR = src/net
NET_BUILD = $(BUILD)/net
OPUS_CFLAGS := $(shell pkg-config --cflags opus 2>/dev/null)
OPUS_LIBS := $(shell pkg-config --libs opus 2>/dev/null || echo -lopus)
NET_SAN ?=
NET_OPT ?= -O2
NET_CXXFLAGS = -std=c++17 $(NET_OPT) -g -Wall -Wextra -Werror -pthread -Iinclude -I$(NET_DIR) $(OPUS_CFLAGS) $(NET_SAN)
NET_CFLAGS = -std=c11 $(NET_OPT) -g -Wall -Wextra -Wpedantic -Werror -I$(NET_DIR) $(NET_SAN)
NET_LIBS = $(OPUS_LIBS) -lm -pthread
NET_LIB_SRCS = $(NET_DIR)/rtp.c $(NET_DIR)/g711.c $(NET_DIR)/codec.cpp $(NET_DIR)/audio_util.cpp \
               $(NET_DIR)/jitter_buffer.cpp $(NET_DIR)/stream.cpp $(NET_DIR)/netsim_core.cpp
NET_HDRS = $(wildcard $(NET_DIR)/*.h) include/latency.h include/wav_io.h
NET_TOOLS = $(NET_BUILD)/swara_netsim $(NET_BUILD)/swara_codec_bench $(NET_BUILD)/swara_rtp_send \
            $(NET_BUILD)/swara_rtp_recv $(NET_BUILD)/swara_netctl

.PHONY: net net-test net-test-asan net-fuzz net-fuzz-libfuzzer net-bench net-loopback

net: $(NET_TOOLS)

$(NET_BUILD):
	mkdir -p $(NET_BUILD)

# The library is rebuilt per configuration (plain / sanitizer) into its own archive.
$(NET_BUILD)/libswaranet$(NET_TAG).a: $(NET_LIB_SRCS) $(NET_HDRS) src/wav_io.cpp | $(NET_BUILD)
	rm -rf $(NET_BUILD)/obj$(NET_TAG) && mkdir -p $(NET_BUILD)/obj$(NET_TAG)
	$(CC) $(NET_CFLAGS) -c $(NET_DIR)/rtp.c -o $(NET_BUILD)/obj$(NET_TAG)/rtp.o
	$(CC) $(NET_CFLAGS) -c $(NET_DIR)/g711.c -o $(NET_BUILD)/obj$(NET_TAG)/g711.o
	for f in codec audio_util jitter_buffer stream netsim_core; do \
	  $(CXX) $(NET_CXXFLAGS) -c $(NET_DIR)/$$f.cpp -o $(NET_BUILD)/obj$(NET_TAG)/$$f.o || exit 1; done
	$(CXX) -std=c++17 $(NET_OPT) -g -Wall -pthread -Iinclude $(NET_SAN) -c src/wav_io.cpp -o $(NET_BUILD)/obj$(NET_TAG)/wav_io.o
	ar rcs $@ $(NET_BUILD)/obj$(NET_TAG)/*.o

$(NET_BUILD)/swara_%: $(NET_DIR)/%.cpp $(NET_BUILD)/libswaranet.a
	$(CXX) $(NET_CXXFLAGS) $< $(NET_BUILD)/libswaranet.a $(NET_LIBS) -o $@

$(NET_BUILD)/swara_netsim: $(NET_DIR)/netsim.cpp $(NET_BUILD)/libswaranet.a
	$(CXX) $(NET_CXXFLAGS) $< $(NET_BUILD)/libswaranet.a $(NET_LIBS) -o $@

net-test: $(NET_BUILD)/libswaranet.a
	$(CXX) $(NET_CXXFLAGS) tests/net/test_net.cpp $(NET_BUILD)/libswaranet.a $(NET_LIBS) -o $(NET_BUILD)/test_net
	./$(NET_BUILD)/test_net

net-test-asan:
	$(MAKE) $(NET_BUILD)/libswaranet_asan.a NET_TAG=_asan NET_OPT=-O1 NET_SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
	$(CXX) $(NET_CXXFLAGS) -O1 -fsanitize=address,undefined -fno-sanitize-recover=all tests/net/test_net.cpp \
	  $(NET_BUILD)/libswaranet_asan.a $(NET_LIBS) -o $(NET_BUILD)/test_net_asan
	./$(NET_BUILD)/test_net_asan

net-fuzz: | $(NET_BUILD)
	$(CC) -std=c11 -g -O1 -DFUZZ_STANDALONE -fsanitize=address,undefined -fno-sanitize-recover=all -I$(NET_DIR) \
	  tests/net/fuzz_rtp.c $(NET_DIR)/rtp.c -o $(NET_BUILD)/fuzz_rtp_standalone
	./$(NET_BUILD)/fuzz_rtp_standalone 1000000

net-fuzz-libfuzzer: | $(NET_BUILD)
	clang -std=c11 -g -O1 -fsanitize=fuzzer,address,undefined -I$(NET_DIR) tests/net/fuzz_rtp.c $(NET_DIR)/rtp.c -o $(NET_BUILD)/fuzz_rtp
	./$(NET_BUILD)/fuzz_rtp -max_total_time=$(FUZZ_SECS)

net-bench: net
	./$(NET_BUILD)/swara_codec_bench test_audio/two_tone.wav test_audio/burst_noise.wav test_audio/music_like.wav
	./$(NET_BUILD)/swara_netsim --input test_audio/music_like.wav --repeat 20 --sweep --delay-ms 20 --jitter-ms 10 --playout-ms 60

net-loopback: net
	python3 tools/net_loopback_test.py
