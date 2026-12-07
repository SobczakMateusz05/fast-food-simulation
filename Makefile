CXX = g++
CXXFLAGS = -Wall -Wextra -Wpedantic

sources = main.cpp config.cpp console.cpp

fast-food: $(sources) config.h console.h
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -std=c++17 $(LDFLAGS) -o $@ $(sources) $(LDLIBS)

.PHONY: clean
clean:
	$(RM) fast-food
