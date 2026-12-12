# 试验箱观察窗无水时段求解服务
# 目标: 静态库 libexposure.a（供相机控制器直接链接）+ HTTP 服务 + CLI
CXX      ?= g++
CXXFLAGS ?= -O2 -std=c++17 -Wall -Wextra -Wpedantic
LDLIBS   := -pthread

BUILD := build
LIB   := $(BUILD)/libexposure.a

.PHONY: all clean
all: $(BUILD)/exposure-server $(BUILD)/exposure-cli

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/exposure.o: src/exposure.cpp include/exposure.h | $(BUILD)
	$(CXX) $(CXXFLAGS) -Iinclude -c $< -o $@

$(LIB): $(BUILD)/exposure.o
	$(AR) rcs $@ $^

$(BUILD)/server.o: src/server.cpp include/exposure.h | $(BUILD)
	$(CXX) $(CXXFLAGS) -Iinclude -c $< -o $@

$(BUILD)/cli.o: src/cli.cpp include/exposure.h | $(BUILD)
	$(CXX) $(CXXFLAGS) -Iinclude -c $< -o $@

$(BUILD)/exposure-server: $(BUILD)/server.o $(LIB)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS)

$(BUILD)/exposure-cli: $(BUILD)/cli.o $(LIB)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS)

clean:
	rm -rf $(BUILD)
