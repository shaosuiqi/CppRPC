#ifndef KRPC_CONFIG_H
#define KRPC_CONFIG_H

#include <string>
#include <string_view>
#include <unordered_map>

class Krpcconfig
{
public:
    // Replace the configuration after a complete read. Errors leave it unchanged.
    void LoadConfigFile(const char* config_file);
    std::string Load(const std::string& key);

private:
    std::unordered_map<std::string, std::string> config_map;
    static std::string_view Trim(std::string_view text);
};

#endif
