CXX = g++
CXXFLAGS = -Wall -Wextra -Wpedantic

sources = main.cpp config.cpp console.cpp processes.cpp ipc.cpp logger.cpp timing.cpp visits.cpp

fast-food: $(sources) config.h console.h exit_codes.h processes.h ipc.h logger.h timing.h visits.h
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -std=c++17 $(LDFLAGS) -o $@ $(sources) $(LDLIBS)

.PHONY: clean
clean:
	$(RM) fast-food
