#pragma once

#include "common/MeshAlias.h"
#include "mesh/types/DirectoryTypes.h"
#include "mesh/types/IDirectoryClient.h"
#include "common/PbrCompat.h"

#include <string>
#include <vector>

namespace pbr {

class IdentityStore;

/**
 * What the people search reads, filled by whoever holds them (the conversations hub today): the directory, null when
 * no HTTP directory provider is configured, and our own identities, to drop them from the hits (null: none dropped).
 */
struct PeopleSearchSources {
  mesh::IDirectoryClient* directory = nullptr;
  IdentityStore* identity = nullptr;
};

/**
 * The directory search both the assistant's "find someone" and the contacts page's "add contact" use:
 * a full Account ID ("account:…") is looked up exactly (not found = empty), anything else is searched,
 * our own identities are dropped, and exact nickname / display-name matches come first.
 */
Roe<std::vector<mesh::DirectoryHit>> SearchDirectoryPeople(const PeopleSearchSources& sources,
                                                           const std::string& query);

} // namespace pbr
