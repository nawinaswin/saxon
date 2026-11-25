#pragma once
#include <string>

namespace saxon {
std::string jsonEscape(const std::string& value);
std::string okResponse(const std::string& data = "");
std::string errorResponse(const std::string& error, const std::string& message);
std::string getJsonValue(const std::string& json, const std::string& key);
int getJsonInt(const std::string& json, const std::string& key, int default_val = 0);
bool getJsonBool(const std::string& json, const std::string& key, bool default_val = false);
bool hasJsonKey(const std::string& json, const std::string& key);
bool parseWholeNumber(const std::string& value, int& out);
std::string trimmed(const std::string& value);
}
