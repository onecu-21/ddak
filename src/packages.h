#pragma once
#include <string>
#include <vector>

// Modules that users add: import name;
std::string findModule(const std::string& name, const std::string& importer);  // the file, or "" when there is none
int moduleCommand(const std::vector<std::string>& args);                       // ddak add, remove, list
