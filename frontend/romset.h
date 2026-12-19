/* Finds the game's ROM files in a folder of zip archives by CRC-32 and size (so split and renamed sets work) and
 * writes them under their MAME names into one zip, the input of the translator (translate.py, samples.py). */
#pragma once
#include <string>

namespace nbbm {

/* writes out_zip from the files found in folder; empty on success, else why not */
std::string write_romset(const std::string &folder, const std::string &out_zip);
/* quick check for the settings page: "FOUND", "MISSING 3 FILES", "NO ZIP FILES", "NOT SET" */
std::string romset_status(const std::string &folder);

} // namespace nbbm
