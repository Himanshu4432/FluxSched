CXX ?= g++
CXXFLAGS ?= -std=c++20 -O2 -Wall -Wextra -Wpedantic -Iinclude -Ibpf

CORE_SRCS := src/policy.cpp src/classifier.cpp

.PHONY: all test clean bpf

all: fluxsched

fluxsched: $(CORE_SRCS) src/main.cpp
	$(CXX) $(CXXFLAGS) $(CORE_SRCS) src/main.cpp -o fluxsched

test: $(CORE_SRCS) tests/test_fluxsched.cpp
	$(CXX) $(CXXFLAGS) $(CORE_SRCS) tests/test_fluxsched.cpp -o test_fluxsched
	./test_fluxsched

# Build Linux 6.12+ sched_ext BPF object (requires clang, bpftool, and scx headers)
bpf:
	clang -g -O2 -target bpf -D__BPF__ -Ibpf -I/usr/include/scx -c bpf/fluxsched.bpf.c -o bpf/fluxsched.bpf.o
	bpftool gen skeleton bpf/fluxsched.bpf.o > bpf/fluxsched.skel.h

clean:
	rm -f fluxsched fluxsched.exe test_fluxsched test_fluxsched.exe bpf/fluxsched.bpf.o bpf/fluxsched.skel.h
