CXX      = g++
CXXFLAGS = -std=c++17 -Iinclude -Wall -Wextra -pthread
LIBS     = -lssh

SRC = src/main.cpp src/ssh_executor.cpp src/health_checker.cpp
OUT = controller

all: $(OUT)

$(OUT): $(SRC)
	$(CXX) $(SRC) -o $(OUT) $(CXXFLAGS) $(LIBS)

clean:
	rm -f $(OUT)

.PHONY: all clean
