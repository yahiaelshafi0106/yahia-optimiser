CXX ?= g++
WIN_CXX ?= x86_64-w64-mingw32-g++
MAC_CXX ?= clang++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -pthread

TARGET_LINUX = yahya-optimizer
TARGET_WIN = Yahya_Optimizer_Win.exe
TARGET_MAC = Yahya_Optimizer_Mac

SRC_LINUX = src/yahya_optimizer_linux.cpp
SRC_WIN = src/yahya_optimizer_win.cpp
SRC_MAC = src/yahya_optimizer_mac.cpp

all: linux

linux: $(TARGET_LINUX)

$(TARGET_LINUX): $(SRC_LINUX)
	$(CXX) $(CXXFLAGS) $(SRC_LINUX) -o $(TARGET_LINUX)

windows: $(TARGET_WIN)

$(TARGET_WIN): $(SRC_WIN)
	$(WIN_CXX) -std=c++17 -O2 -Wall -Wextra -static $(SRC_WIN) -o $(TARGET_WIN)

macos: $(TARGET_MAC)

$(TARGET_MAC): $(SRC_MAC)
	$(MAC_CXX) -std=c++17 -O2 -Wall -Wextra $(SRC_MAC) -o $(TARGET_MAC)

clean:
	rm -f $(TARGET_LINUX) $(TARGET_WIN) $(TARGET_MAC)

.PHONY: all linux windows macos clean
