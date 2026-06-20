CXX       := g++
CXXFLAGS  := -std=c++17 -O3 -march=native -DNDEBUG
INCLUDES  := -Iinclude
LDFLAGS   := -lpthread

SRCS      := benchmark.cpp \
             src/Common.cpp \
             src/ThreadCache.cpp \
             src/CentralCache.cpp \
             src/PageCache.cpp \
             src/PageRadixTree.cpp \
             src/MemoryPool.cpp

TARGET    := benchmark

.PHONY: all run clean

all: $(TARGET)

$(TARGET): $(SRCS) include/memory_pool/MemoryPool.h
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $(SRCS) $(LDFLAGS)

run: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET) bench_results.csv
