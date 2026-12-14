CXX ?= g++
CXXFLAGS := -std=c++17 -O2 -g -Wall -Wextra -pthread -Iinclude
LDLIBS := -pthread

# 有 CTP SDK 时： make HAVE_CTP=1 CTP_DIR=/path/to/ctp
ifdef HAVE_CTP
CTP_DIR ?= /opt/ctp
CXXFLAGS += -DHAVE_CTP -I$(CTP_DIR)/include
LDLIBS += -L$(CTP_DIR)/lib -lthostmduserapi_se -lthosttraderapi_se -Wl,-rpath,$(CTP_DIR)/lib
endif

PROGS := bin/gen_fake bin/quote_proc bin/trade_proc bin/bench_queue

all: $(PROGS)

bin: ; @mkdir -p bin
bin/gen_fake: src/gen_fake.cpp | bin
	$(CXX) $(CXXFLAGS) $< -o $@ $(LDLIBS)
bin/quote_proc: src/quote_proc.cpp | bin
	$(CXX) $(CXXFLAGS) $< -o $@ $(LDLIBS)
bin/trade_proc: src/trade_proc.cpp | bin
	$(CXX) $(CXXFLAGS) $< -o $@ $(LDLIBS)
bin/bench_queue: src/bench_queue.cpp | bin
	$(CXX) $(CXXFLAGS) $< -o $@ $(LDLIBS)

clean: ; rm -rf bin
.PHONY: all clean