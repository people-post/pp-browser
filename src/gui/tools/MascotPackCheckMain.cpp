// pp_mascot_pack_check: the app's own checks of a mascot look pack, for scripts/mascot/pack_mascot.py (one set of rules
// for the app, its preview and the packing tool; docs/contracts/MASCOT_PACKS.md).
//
//   pp_mascot_pack_check payload <payload.json>              the payload's rules (before signing)
//   pp_mascot_pack_check file <packs-v1.json> <public key>   the whole file: format, signature, rules
//
// Prints `ok version=<n> looks=<n>` or `refused <kind>: <why>`; exit 0, 1 refused, 2 usage or unreadable file.
#include "gui/shell/MascotPackFile.h"

#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

int main(int argc, char** argv) {
  const std::string mode = argc > 1 ? argv[1] : "";
  if (!((mode == "payload" && argc == 3) || (mode == "file" && argc == 4))) {
    std::cerr << "usage: pp_mascot_pack_check payload <payload.json> | file <packs-v1.json> <typed public key b64>\n";
    return 2;
  }
  std::ifstream in(argv[2], std::ios::binary);
  if (!in) {
    std::cerr << "cannot read " << argv[2] << "\n";
    return 2;
  }
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  pbr::MascotPackCheck check;
  check.min_version = 1;
  pbr::MascotPackRead read;
  if (mode == "payload") {
    read = pbr::ReadMascotPackPayload(text, check);
  } else {
    check.public_key_b64 = argv[3];
    read = pbr::ReadMascotPackFile(text, check);
  }
  if (!read.content) {
    std::cout << "refused " << pbr::MascotPackRefusalName(read.refusal) << ": " << read.detail << "\n";
    return 1;
  }
  std::cout << "ok version=" << read.version << " looks=" << read.content->pack.looks.size() << "\n";
  return 0;
}
