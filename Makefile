CXX ?= c++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wpedantic -O2

.PHONY: all clean

all: build/termess-server build/termess-client

build/termess-server: src/server.cpp src/protocol.hpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

build/termess-client: src/client.cpp src/protocol.hpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

build:
	mkdir -p $@

clean:
	rm -rf build

.PHONY: test test-unit test-integration test-load

test: test-unit test-integration

test-unit: build/protocol-test
	./build/protocol-test

test-integration: all
	python3 -m unittest discover -s tests -p test_integration.py -v

test-load: all
	python3 -m unittest discover -s tests -p test_load.py -v

build/protocol-test: tests/protocol_test.cpp $(wildcard src/*.hpp) | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)
