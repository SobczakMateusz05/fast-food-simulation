#include "console.h"

#include <iostream>

void print_help() {
    std::cout << R"(Przykład uruchomienia:
  ./fast-food --tp 08:00 --tk 20:00 --limit-lokalu 30 --pojemniki 10,10,8,8,6,6,12,12,12 --wizyty 100

Wymagane opcje:
  --tp, --tk          Godziny otwarcia i zamknięcia w obrębie jednego dnia.
  --limit-lokalu      Maksymalna liczba osób jednocześnie w restauracji.
  --pojemniki         Dziewięć dodatnich pojemności w kolejności P1–P9.
  --wizyty            Dodatnia liczba planowanych wizyt.

Opcjonalnie:
  --limit-procesow    Minimum 7. Domyślnie 16 lub mniej według limitu konta.
  --seed              Ziarno od 0 do 4294967295. Domyślnie losowane.
)";
}

void print_config(const Config& config) {
    std::cout << "Godziny otwarcia: " << config.opening_time << "–" << config.closing_time << '\n'
              << "Limit osób w lokalu: " << config.capacity << '\n'
              << "Pojemności P1–P9:";
    for (const int capacity : config.containers) {
        std::cout << ' ' << capacity;
    }
    std::cout << "\nPlanowane wizyty: " << config.visits << '\n'
              << "Limit procesów symulacji: " << config.process_limit << '\n'
              << "Ziarno losowania: " << config.seed << '\n';
}
