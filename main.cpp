#include "config.h"
#include "console.h"
#include "processes.h"

#include <cstdlib>
#include <iostream>
#include <stdexcept>

int main(int argc, char* argv[]) {
    if (argc > 1 && std::string(argv[1]) == "--rola") {
        if (argc != 11) {
            std::cerr << "Rola wymaga identyfikatorów IPC, danych loggera i danych wizyty.\n";
            return EXIT_FAILURE;
        }
        return run_role(argv[2], argv[3], argv[4], argv[5], argv[6], argv[7], argv[8], argv[9], argv[10]);
    }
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
        std::cout.flush();
        return run_restaurant(*config);
    } catch (const std::invalid_argument& error) {
        std::cerr << "Błąd konfiguracji: " << error.what() << "\nUżyj --help.\n";
        return EXIT_FAILURE;
    } catch (const std::exception& error) {
        std::cerr << "Błąd uruchomienia: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
