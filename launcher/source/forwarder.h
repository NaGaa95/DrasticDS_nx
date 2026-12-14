#pragma once
#include <string>
#include <vector>

struct SDL_Surface;

extern std::string g_forwarderSelfPath;

std::string launcherNroPath();

// A picture as a HOME Menu icon, which is square: whole, and where it leaves room
// in front of a soft copy of itself. Null if the file isn't a usable picture.
SDL_Surface *forwarder_icon(const std::string &path);
bool forwarder_create(const std::string &gameKey, const std::string &name,
                      const std::string &author, const std::string &iconImgPath,
                      const std::vector<std::string> &legacyGameKeys,
                      char *err, std::size_t errSize);
bool forwarder_create_launcher(char *err, std::size_t errSize);
