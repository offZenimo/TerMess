CXX ?= c++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wpedantic -O2

.PHONY: all clean

all: build/termess-server build/termess-client

build/termess-server: src/server.cpp src/protocol.hpp src/options.hpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

build/termess-client: src/client.cpp src/transport.cpp src/protocol.hpp src/options.hpp src/transport.hpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) -o $@ $(filter %.cpp,$^) $(LDLIBS)

build:
	mkdir -p $@

clean:
	rm -rf build
