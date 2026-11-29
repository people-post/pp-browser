#include "feature/conversations/PeopleSearch.h"

#include "common/Utilities.h"
#include "common/directory/PeopleDiscoveryBlocks.h"
#include "lib/people/DirectoryHitRank.h"
#include "lib/people/IdentityStore.h"
#include "lib/people/PeopleLookupFailure.h"

#include <unordered_set>

namespace pbr {

Roe<std::vector<mesh::DirectoryHit>> SearchDirectoryPeople(const PeopleSearchSources& sources,
                                                           const std::string& query) {
  if (sources.directory == nullptr) {
    return Error("Directory not configured");
  }
  std::vector<mesh::DirectoryHit> hits;
  bool searched_exact = false;
  if (const std::optional<std::string> exact_id = NormalizeExactPeopleId(query)) {
    const std::string& id = *exact_id;
    auto hit = sources.directory->LookupByAccount(id);
    if (hit) {
      hits.push_back(*hit);
      searched_exact = true;
    } else if (ClassifyPeopleLookupError(hit.error()) != PeopleLookupFailure::NotFound) {
      return hit.error();
    } else {
      // A bare 43-char token that is not an account may be a nickname of that shape: fall through to search.
      // A prefixed id ("account:") that is not found stays empty.
      searched_exact = HasExactIdPrefix(query);
    }
  }
  if (!searched_exact && hits.empty()) {
    auto found = sources.directory->SearchPeople(query);
    if (!found) {
      return found.error();
    }
    hits = std::move(*found);
    RankDirectoryHits(hits, query);
  }

  std::unordered_set<std::string> self_ids;
  if (sources.identity != nullptr) {
    if (auto identity = sources.identity->Get()) {
      self_ids = SelfIdentityValuesFromLocal(*identity);
    }
  }
  if (self_ids.empty()) {
    return hits;
  }
  std::vector<mesh::DirectoryHit> filtered;
  filtered.reserve(hits.size());
  for (mesh::DirectoryHit& hit : hits) {
    if (DirectoryHitMatchesIdentities(hit, self_ids)) {
      continue;
    }
    filtered.push_back(std::move(hit));
  }
  return filtered;
}

} // namespace pbr
