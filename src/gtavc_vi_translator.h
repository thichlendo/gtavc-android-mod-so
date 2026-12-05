#pragma once

#include <string>

// Strips all GTA: Vice City color/formatting/key control tags (~w~, ~g~, ~r~, ~y~, ~b~, ~h~, ~n~, ~k~~...~)
// and normalizes whitespace.
std::string CleanGtaControlTags(const std::string& raw);

// Translates a cleaned GTA: Vice City English subtitle / mission prompt / help text / big message
// into natural accented Vietnamese (Tiếng Việt có dấu).
// Already-Vietnamese strings are returned unchanged.
std::string TranslateGtavcToVietnamese(const std::string& rawInput);
