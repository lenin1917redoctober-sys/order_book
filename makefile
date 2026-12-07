CXX      := g++
MODE     ?= release

CXXFLAGS := -std=c++20 -Wall -Wextra -Wpedantic -pthread -I. -MMD -MP
LDFLAGS  := -pthread

ifeq ($(MODE),release)
  CXXFLAGS += -O3 -march=native
else ifeq ($(MODE),asan)
  CXXFLAGS += -O1 -g -fsanitize=address,undefined
  LDFLAGS  += -fsanitize=address,undefined
else ifeq ($(MODE),tsan)
  CXXFLAGS += -O1 -g -fsanitize=thread
  LDFLAGS  += -fsanitize=thread
else
  $(error Unknown MODE '$(MODE)'. Use: release, asan, tsan)
endif

BUILD_DIR    := build/$(MODE)
BIN_BOOK     := $(BUILD_DIR)/order_book
BIN_PIPELINE := $(BUILD_DIR)/order_book_pipeline

OBJS := $(BUILD_DIR)/main.o $(BUILD_DIR)/pipeline.o
DEPS := $(OBJS:.o=.d)

.PHONY: all run run-pipeline clean

all: $(BIN_BOOK) $(BIN_PIPELINE)

$(BIN_BOOK): $(BUILD_DIR)/main.o
 $(CXX) $< -o $@ $(LDFLAGS)

$(BIN_PIPELINE): $(BUILD_DIR)/pipeline.o
 $(CXX) $< -o $@ $(LDFLAGS)

$(BUILD_DIR)/%.o: %.cpp | $(BUILD_DIR)
 $(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR):
 mkdir -p $@

run: $(BIN_BOOK)
 ./$(BIN_BOOK)

run-pipeline: $(BIN_PIPELINE)
 ./$(BIN_PIPELINE)

clean:
 rm -rf build

-include $(DEPS)
