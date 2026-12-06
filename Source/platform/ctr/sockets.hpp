#pragma once

#include <string>

namespace devilution {

bool n3ds_socInit(bool (*shouldAbort)() = nullptr);
bool n3ds_socIsInitialized();
void n3ds_socExit();
bool n3ds_initSecureRandom();
std::string n3ds_networkError();
std::string n3ds_localAddress();

} // namespace devilution
