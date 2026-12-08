CXX = g++
CXXFLAGS = -Wall -Wextra -Wpedantic

sources = main.cpp config.cpp console.cpp processes.cpp

fast-food: $(sources) config.h console.h exit_codes.h processes.h
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -std=c++17 $(LDFLAGS) -o $@ $(sources) $(LDLIBS)

.PHONY: clean
clean:
	$(RM) fast-food
