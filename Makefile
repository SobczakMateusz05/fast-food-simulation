CXX = g++
CXXFLAGS = -Wall -Wextra -Wpedantic

sources = main.cpp config.cpp console.cpp processes.cpp ipc.cpp logger.cpp

fast-food: $(sources) config.h console.h exit_codes.h processes.h ipc.h logger.h
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -std=c++17 $(LDFLAGS) -o $@ $(sources) $(LDLIBS)

.PHONY: clean
clean:
	$(RM) fast-food
