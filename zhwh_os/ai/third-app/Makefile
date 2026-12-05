CXX ?= g++
CXXFLAGS ?= -O2 -Wall -Wextra -std=c++17
LDLIBS ?= -lcurl

all: granite_udp_bridge

granite_udp_bridge: granite_udp_bridge.cpp
	$(CXX) $(CXXFLAGS) -o $@ $< $(LDLIBS)

clean:
	rm -f granite_udp_bridge

.PHONY: all clean
