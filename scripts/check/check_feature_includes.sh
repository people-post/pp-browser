#!/usr/bin/env bash
# Guard feature-layer include edges. See src/feature/README.md.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=scripts/check/source_trees.sh
source "$ROOT/scripts/check/source_trees.sh"
FAIL=0

check_absent() {
  local label="$1"
  local pattern="$2"
  local path="$3"
  local trees=() tree
  while IFS= read -r tree; do trees+=("$tree"); done < <(src_trees "$path")
  [[ ${#trees[@]} -gt 0 ]] || return 0
  if rg -q --glob '*.{h,hpp,c,cc,cpp,cxx}' "$pattern" "${trees[@]}" 2>/dev/null; then
    echo "FAIL: $label"
    rg --glob '*.{h,hpp,c,cc,cpp,cxx}' "$pattern" "${trees[@]}" || true
    FAIL=1
  fi
}

check_absent "feature must not include app/" \
  '#include "app/' src/feature

check_absent "feature must not include gui/" \
  '#include "gui/' src/feature

check_absent "settings must not include conversations/" \
  '#include "feature/conversations/' src/feature/settings
check_absent "settings must not include retired feature/ui/" \
  '#include "feature/ui/' src/feature/settings
check_absent "settings must not include gui/" \
  '#include "gui/' src/feature/settings

check_absent "ai must not include conversations/" \
  '#include "feature/conversations/' src/feature/ai
check_absent "ai must not include retired feature/ui/" \
  '#include "feature/ui/' src/feature/ai
check_absent "ai must not include gui/" \
  '#include "gui/' src/feature/ai

check_absent "conversations must not include feature/ai/" \
  '#include "feature/ai/' src/feature/conversations
check_absent "conversations must not include retired feature/ui/" \
  '#include "feature/ui/' src/feature/conversations
check_absent "conversations must not include gui/" \
  '#include "gui/' src/feature/conversations
# Calls and broadcast ride the hub as participants, wired in feature/product (ProductStack).
check_absent "conversations must not include feature/calls|broadcast|product/ or domain/call_media/" \
  '#include "(feature/(calls|broadcast|product)|domain/call_media)/' src/feature/conversations
for module in calls broadcast settings ai; do
  check_absent "$module must not include feature/product/ (only app/ and gui/ compose it)" \
    '#include "feature/product/' "src/feature/$module"
done
# The presenters are the app's (capability-repos CR019): only app/ and gui/ (and pp-app-probe) read them.
for module in conversations calls broadcast settings ai product; do
  check_absent "$module must not include feature/presenters/ (only app/ and gui/ use them)" \
    '#include "feature/presenters/' "src/feature/$module"
done

check_absent "calls must not include conversations/" \
  '#include "feature/conversations/' src/feature/calls
check_absent "calls must not include feature/ai/" \
  '#include "feature/ai/' src/feature/calls
check_absent "calls must not include gui/" \
  '#include "gui/' src/feature/calls

# Broadcast is a sibling of calls (media-client-layers L001 / B008): shared layers only.
check_absent "broadcast must not include calls/" \
  '#include "feature/calls/' src/feature/broadcast
check_absent "calls must not include broadcast/" \
  '#include "feature/broadcast/' src/feature/calls
check_absent "broadcast must not include conversations/" \
  '#include "feature/conversations/' src/feature/broadcast
check_absent "broadcast must not include feature/ai/" \
  '#include "feature/ai/' src/feature/broadcast
check_absent "broadcast must not include gui/" \
  '#include "gui/' src/feature/broadcast

# Live's engine is below the products that compose it (live-sessions LS001): it names none of them, nor the app.
check_absent "live must not include a product's or the app's feature/ (calls, broadcast, conversations, product, ...)" \
  '#include "feature/(calls|broadcast|conversations?|product|presenters|settings|ai|delivery|account)/' src/feature/live
check_absent "live must not include gui/ or app/" \
  '#include "(gui|app)/' src/feature/live

# Include-path bans for retired feature folders (chat → gui/chat; ui → gui; messaging → conversations).
check_absent "must not include retired feature/chat/ path" \
  '#include "feature/chat/' src
check_absent "must not include retired feature/ui/ path" \
  '#include "feature/ui/' src
check_absent "must not include retired feature/messaging/ path" \
  '#include "feature/messaging/' src
for moved in registration node call_media; do
  check_absent "feature/$moved/ moved to domain/$moved/" "#include \"feature/$moved/" src
done
check_absent "must not include retired nested conversations/calls/ path" \
  '#include "feature/conversations/calls/' src

if [[ "$FAIL" -ne 0 ]]; then
  exit 1
fi

echo "OK: feature include edges"
