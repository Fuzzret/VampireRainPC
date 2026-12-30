// A zip of the logs and settings to attach to a bug report.
#pragma once
#include <string>

namespace report
{
    // Writes problem-report-<date>-<time>.zip (.tar.gz on Linux) next to the log (a folder of that
    // name where zips can't be made), with personal
    // details (user folder, player name, internet addresses and password)
    // blanked out, and shows it in Explorer (Windows). Returns its name, or ""
    // if it couldn't be written. Nothing is sent anywhere.
    std::string Save();
}
