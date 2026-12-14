#pragma once

#include <atomic>
#include <cstddef>
#include <string>

enum class RetroAchievementsLoginResult {
  Success,
  Cancelled,
  NetworkUnavailable,
  HttpError,
  InvalidCredentials,
  InvalidResponse,
};

struct RetroAchievementsLoginResponse {
  std::string username;
  std::string token;
  std::string error;
};

RetroAchievementsLoginResult retroAchievementsLoginWithPassword(
    const std::string &username, const char *password,
    RetroAchievementsLoginResponse &response, const std::atomic_bool &cancel);

void retroAchievementsClearSecret(void *data, std::size_t size);
