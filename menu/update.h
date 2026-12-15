// this finds the latest github release using curl and tar and installs it over the current one without reading config/ 
// i think its better this way because some cavemen dont have winrar or 7zip FOR SOME REASON
#pragma once
#include "files.h"

struct Release { std::string tag, url, sha256; }; // empty tags mean latest version
Release find_update(const std::string& version);
std::string install_update(const Release& release, const fs::path& repo); // error or ""
