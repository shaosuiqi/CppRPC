#include "Krpcconfig.h"

#include <fstream>
#include <stdexcept>

void Krpcconfig::LoadConfigFile(const char* config_file)
{
    if (config_file == nullptr || *config_file == '\0')
        throw std::invalid_argument("Configuration path is empty.");

    std::ifstream input(config_file);
    if (!input.is_open())
        throw std::runtime_error(std::string("Cannot open configuration file: ") + config_file);

    decltype(config_map) parsed;
    std::string line;
    std::size_t line_number = 0;
    while (std::getline(input, line))
    {
        ++line_number;
        const std::string_view entry = Trim(line);
        if (entry.empty() || entry.front() == '#')
            continue;

        const auto equals = entry.find('=');
        const auto key = Trim(entry.substr(0, equals));
        if (equals == std::string_view::npos || key.empty())
            throw std::runtime_error("Invalid configuration entry at line " + std::to_string(line_number));

        const auto value = Trim(entry.substr(equals + 1));
        // Preserve the original first-definition-wins rule for duplicate keys.
        parsed.try_emplace(std::string(key), value);
    }
    if (input.bad() || !input.eof())
        throw std::runtime_error(std::string("Cannot read configuration file: ") + config_file);

    config_map.swap(parsed);
}

std::string Krpcconfig::Load(const std::string& key)
{
    const auto entry = config_map.find(key);
    return entry == config_map.end() ? std::string{} : entry->second;
}

std::string_view Krpcconfig::Trim(std::string_view text)
{
    constexpr std::string_view whitespace = " \t\r\n";
    const auto first = text.find_first_not_of(whitespace);
    if (first == std::string_view::npos)
        return {};
    const auto last = text.find_last_not_of(whitespace);
    return text.substr(first, last - first + 1);
}
