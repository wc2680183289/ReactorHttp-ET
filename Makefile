PROJECT := reactor_http
CXX := g++
CXXFLAGS := -std=c++17 -O2 -pthread -Wall -Wextra

SRC_DIR := .
BIN_DIR := bin
TARGET := $(BIN_DIR)/$(PROJECT)
SRCS := $(wildcard $(SRC_DIR)/*.cpp)

PORT ?= 10000
ROOT ?= /home/wuchen/projects/ReactorHttp-cpp

.PHONY: all build run clean rebuild

all: build

build: $(TARGET)

$(TARGET): $(SRCS) | $(BIN_DIR)
	$(CXX) $(CXXFLAGS) $(SRCS) -o $@

$(BIN_DIR):
	mkdir -p $(BIN_DIR)

run: build
	$(TARGET) $(PORT) $(ROOT)

clean:
	rm -f $(TARGET)

rebuild: clean build
