#include "config.h"
#include "console.h"

#include <cstdlib>
#include <iostream>
#include <stdexcept>

int main(int argc, char* argv[]) {
    if (argc == 2 && std::string(argv[1]) == "--help") {
        print_help();
        return EXIT_SUCCESS;
    }

    try {
        const auto config = read_config(argc, argv);
        if (!config) {
            return EXIT_FAILURE;
        }
        print_config(*config);
    } catch (const std::invalid_argument& error) {
        std::cerr << "Błąd konfiguracji: " << error.what() << "\nUżyj --help.\n";
        return EXIT_FAILURE;
    } catch (const std::exception& error) {
        std::cerr << "Błąd uruchomienia: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
