CXX ?= c++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wpedantic -O2

BLUEZ_LIBS ?= $(if $(wildcard /usr/include/bluetooth/hci_lib.h),-lbluetooth)
ifneq ($(strip $(BLUEZ_LIBS)),)
build/termess-client: CPPFLAGS += -DTERMESS_BLUEZ_DISCOVERY
endif

.PHONY: all clean

all: build/termess-server build/termess-client

build/termess-server: src/server.cpp src/chat.cpp src/files.cpp src/storage.cpp src/chat.hpp src/storage.hpp src/protocol.hpp src/options.hpp src/integer.hpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) -o $@ $(filter %.cpp,$^) $(LDLIBS) -lsqlite3

build/termess-client: src/client.cpp src/bluetooth.cpp src/bluetooth_nearby.cpp src/bluetooth_nearby.hpp src/bluetooth_conversation.hpp src/transport.cpp src/protocol.hpp src/options.hpp src/integer.hpp src/transport.hpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) -o $@ $(filter %.cpp,$^) $(LDLIBS) $(BLUEZ_LIBS) -pthread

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
