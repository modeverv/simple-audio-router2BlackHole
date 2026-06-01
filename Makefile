CXX ?= clang++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wpedantic -O2
TEST_CXXFLAGS ?= $(CXXFLAGS) -Wno-unused-function
LDFLAGS ?= -framework CoreAudio -framework CoreFoundation

TARGET := simple-audio-router2BlackHole
SRC := src/main.cpp
TEST_TARGET := tests/test_main

.PHONY: all clean test

all: $(TARGET)

$(TARGET): $(SRC)
	$(CXX) $(CXXFLAGS) $(SRC) $(LDFLAGS) -o $@

$(TEST_TARGET): tests/test_main.cpp $(SRC)
	$(CXX) $(TEST_CXXFLAGS) tests/test_main.cpp $(LDFLAGS) -o $@

test: $(TEST_TARGET)
	./$(TEST_TARGET)

clean:
	rm -f $(TARGET) $(TEST_TARGET)
