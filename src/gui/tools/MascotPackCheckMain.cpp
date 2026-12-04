// pp_mascot_pack_check: the app's own checks of mascot look packs and key lists, for scripts/mascot/pack_mascot.py (one
// set of rules for the app, its preview and the packing tool; docs/contracts/MASCOT_PACKS.md).
//
//   pp_mascot_pack_check payload <payload.json>                       the pack payload's rules (before signing)
//   pp_mascot_pack_check pack <pack.json> <key id> <public key b64>  a signed pack, as if that key were in the list
//   pp_mascot_pack_check keys <keys.json> <root b64> [<root b64>]     a signed key list against the given roots
//
// Prints `ok …` or `refused <kind>: <why>`; exit 0, 1 refused, 2 usage or unreadable file.
#include "gui/shell/MascotPackFile.h"

#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

int main(int argc, char** argv) {
  const std::string mode = argc > 1 ? argv[1] : "";
  if (!((mode == "payload" && argc == 3) || (mode == "pack" && argc == 5) ||
        (mode == "keys" && (argc == 4 || argc == 5)))) {
    std::cerr << "usage: pp_mascot_pack_check payload <payload.json> | pack <pack.json> <key id> <public key b64> | "
                 "keys <keys.json> <root b64> [<root b64>]\n";
    return 2;
  }
  std::ifstream in(argv[2], std::ios::binary);
  if (!in) {
    std::cerr << "cannot read " << argv[2] << "\n";
    return 2;
  }
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (mode == "keys") {
    std::vector<std::string> roots(argv + 3, argv + argc);
    const pbr::MascotKeyListRead read = pbr::ReadMascotKeyList(text, roots, 0);
    if (!read.list) {
      std::cout << "refused " << pbr::MascotPackRefusalName(read.refusal) << ": " << read.detail << "\n";
      return 1;
    }
    std::cout << "ok list_version=" << read.list->list_version << " keys=" << read.list->keys.size() << "\n";
    return 0;
  }
  pbr::MascotPackCheck check;
  check.min_version = 1;
  pbr::MascotPackRead read;
  if (mode == "payload") {
    read = pbr::ReadMascotPackPayload(text, check);
  } else {
    check.now_unix = 0;
    check.keys = pbr::MascotKeyList{1, {{argv[3], argv[4], 0, 0}}};
    read = pbr::ReadMascotPackFile(text, check);
  }
  if (!read.content) {
    std::cout << "refused " << pbr::MascotPackRefusalName(read.refusal) << ": " << read.detail << "\n";
    return 1;
  }
  std::cout << "ok version=" << read.version << " looks=" << read.content->pack.looks.size() << "\n";
  return 0;
}
